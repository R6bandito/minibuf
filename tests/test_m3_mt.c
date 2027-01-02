#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "mb_access.h"
#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_ext.h"
#include "mb_share.h"

/*
 * MiniBuf Phase 3 Step 2 (T08): Multi-threaded + Simulated-ISR Stress Test.
 *
 * Exercises true concurrent access across 6 POSIX threads sharing one static
 * MiniBuf instance using the host port critical sections (pthread_mutex_t):
 *   - 2 workers: alloc / alloc_chain / clone / slice / COW make_writable / free
 *   - 2 workers: alloc / cat / split / prepend / pullup / linearize / compact_small / free
 *   - 1 simulated ISR thread (__thread t_in_isr = 1): attach non-ISR-safe ext & free
 *   - 1 service task thread: drains reclaim_head via mb_service(8) in task context
 *
 * All printf output is strictly ASCII.
 */

#define P0_SIZE      32u
#define P0_COUNT     48u
#define P1_SIZE      64u
#define P1_COUNT     32u
#define P2_SIZE      128u
#define P2_COUNT     24u
#define DESC_COUNT   192u
#define EXT_COUNT    64u
#define EXT_BUF_SZ   64u
#define NPOOLS       3u

#define ITERS_WORKER 15000u
#define ITERS_ISR    8000u

/* --- Host pthread critical section & thread-local simulated ISR --- */
static pthread_mutex_t g_crit_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_stat_mtx = PTHREAD_MUTEX_INITIALIZER;
static __thread int    t_in_isr   = 0;

void mb_host_crit_enter(void) {
    pthread_mutex_lock(&g_crit_mtx);
}

void mb_host_crit_exit(void) {
    pthread_mutex_unlock(&g_crit_mtx);
}

int mb_host_in_isr(void) {
    return t_in_isr;
}

/* --- Static MiniBuf backing storage --- */
static uint8_t      g_p0_mem[P0_COUNT * P0_SIZE];
static mb_blk_hdr_t g_p0_ctrl[P0_COUNT];
static uint8_t      g_p1_mem[P1_COUNT * P1_SIZE];
static mb_blk_hdr_t g_p1_ctrl[P1_COUNT];
static uint8_t      g_p2_mem[P2_COUNT * P2_SIZE];
static mb_blk_hdr_t g_p2_ctrl[P2_COUNT];
static mb_pool_rt_t g_rts[NPOOLS];
static mb_desc_t    g_descs[DESC_COUNT];
static mb_ext_t     g_exts[EXT_COUNT];

static const uint16_t g_reserves[NPOOLS] = { 2u, 2u, 1u };
static const mb_pool_cfg_t g_pools[NPOOLS] = {
    { g_p0_mem, g_p0_ctrl, P0_SIZE, P0_COUNT, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, P1_SIZE, P1_COUNT, MB_POOL_ATTR_NORMAL, 1u },
    { g_p2_mem, g_p2_ctrl, P2_SIZE, P2_COUNT, MB_POOL_ATTR_DMA,    2u }
};

/* --- Simulated external memory owner pool (protected by its own mutex) --- */
static uint8_t         g_ext_mem[EXT_COUNT][EXT_BUF_SZ];
static uint8_t         g_ext_used[EXT_COUNT];
static pthread_mutex_t g_ext_mtx = PTHREAD_MUTEX_INITIALIZER;

static int             g_isr_done          = 0; /* Protected by g_stat_mtx */
static uint32_t        g_multiseg[2]; /* One writer per slot, checked after join */
static uint32_t        g_ext_alloc_cnt     = 0u;
static uint32_t        g_ext_free_cnt      = 0u;
static uint32_t        g_isr_cb_violations = 0u;
static uint32_t        g_data_corrupt      = 0u;
static uint32_t        g_notify_cnt        = 0u;
static uint32_t        g_svc_drained       = 0u;
static uint32_t        g_worker_ops        = 0u;

static int  g_pass = 0;
static int  g_fail = 0;

static void record_check(int cond, const char *expr, const char *file, int line) {
    if (cond)
        g_pass++;
    else {
        g_fail++;
        printf("  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) record_check((cond) ? 1 : 0, #cond, __FILE__, __LINE__)

static void add_corrupt(void) {
    pthread_mutex_lock(&g_stat_mtx);
    g_data_corrupt++;
    pthread_mutex_unlock(&g_stat_mtx);
}

static uint32_t        g_err_hook_cnt      = 0u;

/* Verify on_error executes strictly outside critical section (calling mb_ref_count re-acquires mutex) */
static void on_error_reenter_cb(mb_err_t code, const void *obj, const char *site) {
    (void)code;
    (void)obj;
    (void)site;
    (void)mb_ref_count(NULL);
    /* Acquiring mb_alloc/mb_free inside on_error would deadlock if the non-recursive mutex were still held */
    {
        mb_desc_t *probe = NULL;
        if (mb_alloc(8u, 0u, MB_ALLOC_NONE, &probe) == MB_OK)
            mb_free(probe);
    }
    g_err_hook_cnt++;
}

static void add_ops(uint32_t n) {
    pthread_mutex_lock(&g_stat_mtx);
    g_worker_ops += n;
    pthread_mutex_unlock(&g_stat_mtx);
}

static uint32_t rng_step(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void fill_pattern(uint8_t *buf, uint16_t len, uint8_t seed) {
    uint16_t i;
    for (i = 0u; i < len; i++)
        buf[i] = (uint8_t)(seed + i * 3u);
}

static int verify_pattern(const uint8_t *buf, uint16_t len, uint8_t seed) {
    uint16_t i;
    for (i = 0u; i < len; i++) {
        if (buf[i] != (uint8_t)(seed + i * 3u))
            return 0;
    }
    return 1;
}

static int ext_slot_alloc(void) {
    uint32_t i;
    pthread_mutex_lock(&g_ext_mtx);
    for (i = 0u; i < EXT_COUNT; i++) {
        if (g_ext_used[i] == 0u) {
            g_ext_used[i] = 1u;
            g_ext_alloc_cnt++;
            pthread_mutex_unlock(&g_ext_mtx);
            return (int)i;
        }
    }
    pthread_mutex_unlock(&g_ext_mtx);
    return -1;
}

static void ext_free_cb(void *base, uint16_t cap, void *arg) {
    uint32_t idx = (uint32_t)(uintptr_t)arg;
    (void)base;
    (void)cap;
    if (t_in_isr != 0) {
        pthread_mutex_lock(&g_stat_mtx);
        g_isr_cb_violations++;
        pthread_mutex_unlock(&g_stat_mtx);
    }
    pthread_mutex_lock(&g_ext_mtx);
    if (idx < EXT_COUNT)
        g_ext_used[idx] = 0u;
    g_ext_free_cnt++;
    pthread_mutex_unlock(&g_ext_mtx);
}

static void svc_notify_cb(uint32_t svc_flags) {
    (void)svc_flags;
    pthread_mutex_lock(&g_stat_mtx);
    g_notify_cnt++;
    pthread_mutex_unlock(&g_stat_mtx);
}

/* Worker group A: alloc / alloc_chain / clone / slice / COW / free */
static void *worker_share_cow(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;
    uint32_t rng = 0x13579BDFu ^ (id * 0x9E3779B9u);
    uint32_t ok_ops = 0u;
    uint32_t iter;
    uint8_t tmp[256];
    uint8_t out[256];

    t_in_isr = 0;
    for (iter = 0u; iter < ITERS_WORKER; iter++) {
        uint16_t sz = (uint16_t)(8u + (rng_step(&rng) % 160u));
        uint8_t seed = (uint8_t)(rng_step(&rng) & 0xFFu);
        mb_desc_t *a = NULL;
        mb_desc_t *b = NULL;
        mb_desc_t *s = NULL;
        mb_err_t err;

        if ((iter & 1u) == 0u)
            err = mb_alloc(sz, 8u, MB_ALLOC_FALLBACK_UP, &a);
        else
            err = mb_alloc_chain(sz, 4u, MB_ALLOC_ALLOW_CHAIN, &a);
        if (err != MB_OK)
            continue;

        /* A request larger than every tier forces the free_cnt scan while
         * the other workers repeatedly pop and return blocks. */
        if (sz > P2_SIZE && a->next != NULL)
            g_multiseg[id]++;
        fill_pattern(tmp, sz, seed);
        if (mb_copy_in(a, 0u, sz, tmp) != MB_OK)
            add_corrupt();

        if (mb_clone(a, 0u, &b) == MB_OK) {
            /* Shared write must be rejected */
            if (mb_copy_in(b, 0u, 1u, tmp) == MB_OK)
                add_corrupt();
            /* Slice middle range */
            if (sz > 6u) {
                uint16_t off = (uint16_t)(1u + (rng_step(&rng) % (sz - 4u)));
                uint16_t sl  = (uint16_t)(1u + (rng_step(&rng) % (sz - off)));
                if (mb_slice(a, off, sl, 0u, &s) == MB_OK) {
                    if ((mb_copy_out(s, 0u, sl, out) != sl) ||
                            !verify_pattern(out, sl, (uint8_t)(seed + off * 3u)))
                        add_corrupt();
                    mb_free(s);
                }
            }
            /* COW on clone b and verify original a stays intact */
            if (mb_make_writable(b) == MB_OK) {
                uint8_t flip = (uint8_t)(tmp[0] ^ 0xFFu);
                if (mb_copy_in(b, 0u, 1u, &flip) != MB_OK)
                    add_corrupt();
            }
            if ((mb_copy_out(a, 0u, sz, out) != sz) || !verify_pattern(out, sz, seed))
                add_corrupt();
            mb_free(b);
        }
        mb_free(a);
        ok_ops++;
    }
    add_ops(ok_ops);
    return NULL;
}

/* Worker group B: alloc / cat / split / prepend / pullup / linearize / compact */
static void *worker_chain_access(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;
    uint32_t rng = 0x2468ACE0u ^ (id * 0x85EBCA6Bu);
    uint32_t ok_ops = 0u;
    uint32_t iter;
    uint8_t tmp1[64];
    uint8_t tmp2[64];
    uint8_t expect[128];
    uint8_t out[128];

    t_in_isr = 0;
    for (iter = 0u; iter < ITERS_WORKER; iter++) {
        uint16_t l1 = (uint16_t)(4u + (rng_step(&rng) % 28u));
        uint16_t l2 = (uint16_t)(4u + (rng_step(&rng) % 28u));
        uint8_t s1 = (uint8_t)(rng_step(&rng) & 0xFFu);
        uint8_t s2 = (uint8_t)(rng_step(&rng) & 0xFFu);
        mb_desc_t *a = NULL;
        mb_desc_t *b = NULL;
        mb_desc_t *tail = NULL;
        uint8_t *dp = NULL;

        if (mb_alloc(l1, 4u, MB_ALLOC_FALLBACK_UP, &a) != MB_OK)
            continue;
        if (mb_alloc(l2, 0u, MB_ALLOC_FALLBACK_UP, &b) != MB_OK) {
            mb_free(a);
            continue;
        }
        fill_pattern(tmp1, l1, s1);
        fill_pattern(tmp2, l2, s2);
        memcpy(mb_data(a), tmp1, l1);
        memcpy(mb_data(b), tmp2, l2);
        memcpy(expect, tmp1, l1);
        memcpy(expect + l1, tmp2, l2);

        if (mb_cat(a, b) != MB_OK) {
            mb_free(b);
            mb_free(a);
            continue;
        }
        if (mb_pullup(&a, (uint16_t)(l1 + 2u), &dp) == MB_OK) {
            if ((dp == NULL) || (memcmp(dp, expect, (uint16_t)(l1 + 2u)) != 0))
                add_corrupt();
        }
        if (mb_split(a, (uint16_t)(l1 + 1u), &tail) == MB_OK) {
            if (mb_cat(a, tail) != MB_OK)
                mb_free(tail);
        }
        if (mb_linearize(&a, 6u) == MB_OK) {
            uint16_t tot = mb_tot_len(a);
            if ((mb_copy_out(a, 0u, tot, out) != tot) || (memcmp(out, expect, tot) != 0))
                add_corrupt();
        }
        (void)mb_compact_small(&a, 64u);
        mb_free(a);
        ok_ops++;
    }
    add_ops(ok_ops);
    return NULL;
}

/* Simulated ISR thread: attaches non-ISR-safe external blocks and frees them in ISR */
static void *worker_isr_ext(void *arg) {
    uint32_t rng = 0xDEADBEEFu;
    uint32_t iter;
    uint32_t ok_ops = 0u;
    (void)arg;

    t_in_isr = 1;
    for (iter = 0u; iter < ITERS_ISR; iter++) {
        int slot = ext_slot_alloc();
        mb_desc_t *d = NULL;
        mb_desc_t *cl = NULL;
        if (slot < 0) {
            sched_yield();
            continue;
        }
        memset(g_ext_mem[slot], (int)(iter & 0xFFu), EXT_BUF_SZ);
        if (mb_attach_ext(g_ext_mem[slot], EXT_BUF_SZ, 0u, EXT_BUF_SZ,
                          MB_BF_DMA, ext_free_cb, (void *)(uintptr_t)slot, &d) != MB_OK) {
            pthread_mutex_lock(&g_ext_mtx);
            g_ext_used[slot] = 0u;
            g_ext_free_cnt++;
            pthread_mutex_unlock(&g_ext_mtx);
            continue;
        }
        if ((rng_step(&rng) & 1u) != 0u) {
            if (mb_clone(d, MB_DF_VIEW_RO, &cl) == MB_OK)
                mb_free(cl);
        }
        /* Free inside simulated ISR: MUST defer to reclaim_head, never run callback here! */
        mb_free(d);
        ok_ops++;
    }
    t_in_isr = 0;
    add_ops(ok_ops);
    pthread_mutex_lock(&g_stat_mtx);
    g_isr_done = 1;
    pthread_mutex_unlock(&g_stat_mtx);
    return NULL;
}

/* Background service thread: drains deferred reclaim_head strictly in task context */
static void *worker_service_task(void *arg) {
    (void)arg;
    t_in_isr = 0;
    for (;;) {
        uint16_t n = mb_service(8u);
        int done;
        pthread_mutex_lock(&g_stat_mtx);
        g_svc_drained += n;
        done = g_isr_done;
        pthread_mutex_unlock(&g_stat_mtx);
        if (done)
            break; /* main drains any remaining items after joining */
        if (n == 0u)
            sched_yield();
    }
    return NULL;
}

int main(void) {
    mb_init_cfg_t cfg;
    const mb_core_t *c;
    pthread_t th[6];
    uint16_t tail_drain;

    printf("MiniBuf M3 Step 2 (T08 Multi-Threaded + Simulated-ISR) Stress Test\n");
    printf("=== Launching 6 Concurrent Threads ===\n");

    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = g_reserves;
    cfg.npools        = NPOOLS;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = DESC_COUNT;
    cfg.ext_storage   = g_exts;
    cfg.ext_count     = EXT_COUNT;
    cfg.svc_notify    = svc_notify_cb;
    cfg.on_error      = on_error_reenter_cb;
    memset(g_ext_used, 0, sizeof(g_ext_used));

    CHECK(mb_init(&cfg) == MB_OK);
    c = mb_core_get();

    CHECK(pthread_create(&th[0], NULL, worker_share_cow,    (void *)(uintptr_t)0) == 0);
    CHECK(pthread_create(&th[1], NULL, worker_share_cow,    (void *)(uintptr_t)1) == 0);
    CHECK(pthread_create(&th[2], NULL, worker_chain_access, (void *)(uintptr_t)2) == 0);
    CHECK(pthread_create(&th[3], NULL, worker_chain_access, (void *)(uintptr_t)3) == 0);
    CHECK(pthread_create(&th[4], NULL, worker_isr_ext,      NULL) == 0);
    CHECK(pthread_create(&th[5], NULL, worker_service_task, NULL) == 0);

    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    pthread_join(th[2], NULL);
    pthread_join(th[3], NULL);
    pthread_join(th[4], NULL);
    pthread_join(th[5], NULL);

    /* Final drain in task context */
    tail_drain = mb_service(0u);
    g_svc_drained += tail_drain;

    printf("  [STATS] worker_ops=%lu | ext_alloc=%lu | ext_free=%lu | svc_drained=%lu | notify=%lu\n",
           (unsigned long)g_worker_ops,
           (unsigned long)g_ext_alloc_cnt,
           (unsigned long)g_ext_free_cnt,
           (unsigned long)g_svc_drained,
           (unsigned long)g_notify_cnt);
    printf("  [POOLS] P0=%u/%u (min=%u) | P1=%u/%u (min=%u) | P2=%u/%u (min=%u) | DESC=%u/%u (min=%u) | EXT=%u/%u (min=%u)\n",
           (unsigned)c->pool_rts[0].free_cnt, (unsigned)P0_COUNT, (unsigned)c->pool_rts[0].min_free,
           (unsigned)c->pool_rts[1].free_cnt, (unsigned)P1_COUNT, (unsigned)c->pool_rts[1].min_free,
           (unsigned)c->pool_rts[2].free_cnt, (unsigned)P2_COUNT, (unsigned)c->pool_rts[2].min_free,
           (unsigned)c->desc_pool.free_cnt,   (unsigned)DESC_COUNT, (unsigned)c->desc_pool.min_free,
           (unsigned)c->ext_pool.free_cnt,    (unsigned)EXT_COUNT,  (unsigned)c->ext_pool.min_free);

    CHECK(g_multiseg[0] > 0u && g_multiseg[1] > 0u);
    CHECK(g_notify_cnt > 0u && g_svc_drained == g_notify_cnt);
    CHECK(g_data_corrupt == 0u);
    CHECK(g_isr_cb_violations == 0u);
    CHECK(g_ext_alloc_cnt == g_ext_free_cnt);
    CHECK(c->pool_rts[0].free_cnt == P0_COUNT);
    CHECK(c->pool_rts[1].free_cnt == P1_COUNT);
    CHECK(c->pool_rts[2].free_cnt == P2_COUNT);
    CHECK(c->desc_pool.free_cnt   == DESC_COUNT);
    CHECK(c->ext_pool.free_cnt    == EXT_COUNT);
    CHECK(c->reclaim_head == NULL);
    CHECK((c->svc_flags & MB_SVC_RECLAIM_PENDING) == 0u);

    /* Verify on_error runs strictly outside critical section on both entry and ref0 error paths */
    {
        mb_desc_t *bad = NULL;
        mb_desc_t bogus;
        memset(&bogus, 0, sizeof(bogus));
        mb_free(&bogus); /* Entry-path invalid pointer -> on_error calls mb_alloc/mb_free safely */
        CHECK(g_err_hook_cnt == 1u);

        CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &bad) == MB_OK);
        if (bad != NULL) {
            mb_blk_hdr_t *blk = bad->blk;
            blk->ref_or_next = 0u; /* Inject ref=0 fault to hit inner mb_free_ref0 branch */
            mb_free(bad);          /* Must exit non-recursive mutex before invoking on_error */
            CHECK(g_err_hook_cnt == 2u);
            /* Restore leaked block directly so pool count returns to clean state */
            CHECK(mb_pool_free_blk(&g_pools[blk->src_id], &g_rts[blk->src_id], blk) == MB_OK);
        }
        CHECK(c->pool_rts[0].free_cnt == P0_COUNT);
        CHECK(c->desc_pool.free_cnt   == DESC_COUNT);
    }

    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
