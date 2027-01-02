#include "mb_buf.h"

#include <string.h>

/*
 * @file    mb_buf.c
 * @brief   Core buffer view layer and global coordinator (spec sections 3.7, 4.3, 4.6, 5.1, 5.3, 5.4).
 *
 * Purpose:
 *   Owns the private global MiniBuf singleton (g_core) coordinating all fixed-size
 *   block pools and the descriptor pool. Provides class-selecting allocation, safe
 *   per-segment freeing, view queries, offset manipulation, and shared-descriptor duplication.
 *
 * Provided API:
 *   - Core setup:  mb_init(), mb_core_get(), mb_blk_base(), mb_blk_cap()
 *   - Lifecycle:   mb_alloc(), mb_free(), mb_is_writable()
 *   - View query:  mb_data(), mb_len(), mb_tot_len(), mb_headroom(), mb_tailroom()
 *   - View ops:    mb_push(), mb_pull(), mb_put(), mb_trim(), mb_reserve()
 *   - Shared util: mb_seg_dup_raw() (reused by mb_split / mb_clone / mb_slice)
 *
 * Key invariants & design notes:
 *   - Pool configs must be sorted by ascending blk_size with pools[i].src_id == i,
 *     allowing O(1) pool lookup directly via blk->src_id.
 *   - Write permission check is lock-free: !(VIEW_RO) && ref==1 && !(RO | DEV_OWNED).
 *   - Expanding ops (push/put/reserve) require writable; shrinking ops (pull/trim)
 *     are safe even on shared/read-only views.
 *   - headroom()/tailroom() return 0 on non-writable views to prevent unsafe expansion.
 *   - mb_alloc() reserves descriptor + block atomically in one short critical section
 *     and initializes fields outside it; mb_free() enters one critical section per segment.
 *   - Size + headroom checks widen to uint32_t to prevent uint16_t wraparound overflow.
 */

static mb_core_t g_core;

/* Report an error, update diagnostics under crit section, and invoke error hook outside lock */
static void mb_report_err(mb_err_t code, const void *obj, const char *site) {
    mb_crit_state_t cs;
    mb_error_hook_t hook;

    MB_CRIT_ENTER(cs);
    g_core.err_cnt++;
    g_core.last_err = code;
    hook = g_core.on_error;
    MB_CRIT_EXIT(cs);

    if (hook != NULL)
        hook(code, obj, site);
}

/* Initialize global MiniBuf core state and all static pools */
mb_err_t mb_init(const mb_init_cfg_t *cfg) {
    uint8_t i;
    mb_err_t err;
    memset(&g_core, 0, sizeof(g_core));
    if ((cfg == NULL) || (cfg->pools == NULL) || (cfg->pool_rts == NULL) || (cfg->desc_storage == NULL) ||
            (cfg->npools == 0u) || (cfg->npools > MB_MAX_POOLS) || (cfg->desc_count == 0u)) 
        return MB_E_INVAL;

    /* Validate pools are ordered by ascending blk_size and initialize each tier */
    for (i = 0u; i < cfg->npools; i++) {
        uint16_t reserve = 0u;
        if (cfg->pools[i].src_id != i) 
            return MB_E_INVAL;
        if ((i > 0u) && (cfg->pools[i].blk_size < cfg->pools[i - 1u].blk_size)) 
            return MB_E_INVAL;
        if (cfg->pool_reserves != NULL) 
            reserve = cfg->pool_reserves[i];
        err = mb_pool_init(&cfg->pools[i], &cfg->pool_rts[i], reserve);
        if (err != MB_OK) 
            return err;
    }

    err = mb_desc_pool_init(&g_core.desc_pool, cfg->desc_storage, cfg->desc_count); /* Initialize descriptor pool */
    if (err != MB_OK) 
        return err;
    /* Optional Phase 3 external memory control object pool */
    if ((cfg->ext_storage != NULL) && (cfg->ext_count > 0u)) {
        err = mb_ext_pool_init(&g_core.ext_pool, cfg->ext_storage, cfg->ext_count);
        if (err != MB_OK)
            return err;
    }
    g_core.pools       = cfg->pools;
    g_core.pool_rts    = cfg->pool_rts;
    g_core.npools      = cfg->npools;
    g_core.svc_notify  = cfg->svc_notify;
    g_core.on_error    = cfg->on_error;
    g_core.initialized = true;

    return MB_OK;
}

/* Return a read-only pointer to the global core state (diagnostics/tests) */
const mb_core_t *mb_core_get(void) {
    return &g_core;
}

/* Internal mutable accessor shared strictly with mb_ext.c (avoids exposing g_core globally) */
mb_core_t *mb_core_get_mut(void) {
    return &g_core;
}

/* Compute payload base address from a block control header */
uint8_t *mb_blk_base(const mb_blk_hdr_t *blk) {
    if (!g_core.initialized || (blk == NULL))
        return NULL;
    if (blk->src_id == MB_SRC_EXT)
        return ((const mb_ext_t *)blk)->base;   /* hdr sits at offset 0 of mb_ext_t */
    if (blk->src_id >= g_core.npools)
        return NULL;
    return mb_pool_blk_base(&g_core.pools[blk->src_id], blk);
}

/* Get total payload capacity of the pool or external block referenced by blk */
uint16_t mb_blk_cap(const mb_blk_hdr_t *blk) {
    if (!g_core.initialized || (blk == NULL))
        return 0u;
    if (blk->src_id == MB_SRC_EXT)
        return ((const mb_ext_t *)blk)->cap;
    if (blk->src_id >= g_core.npools)
        return 0u;
    return g_core.pools[blk->src_id].blk_size;
}

/* Internal write permission check shared by mb_is_writable / mb_push / mb_put / mb_reserve */
static mb_err_t mb_check_writable(const mb_desc_t *seg) {
    mb_crit_state_t cs;
    uint8_t bflags;
    uint16_t ref;

    if ((seg == NULL) || (seg->blk == NULL))
        return MB_E_INVAL;
    if ((seg->flags & MB_DF_VIEW_RO) != 0u)
        return MB_E_RO;

    /* Synchronize shared block header snapshot with concurrent mb_free / mb_seg_dup_raw */
    MB_CRIT_ENTER(cs);
    bflags = seg->blk->bflags;
    ref    = seg->blk->ref_or_next;
    MB_CRIT_EXIT(cs);

    if ((bflags & MB_BF_DEV_OWNED) != 0u)
        return MB_E_BUSY;
    if ((bflags & MB_BF_RO) != 0u)
        return MB_E_RO;
    if (((bflags & MB_BF_FREE) != 0u) || (ref != 1u))
        return MB_E_SHARED;
    return MB_OK;
}

bool mb_is_writable(const mb_desc_t *seg) {
    return (mb_check_writable(seg) == MB_OK);
}

mb_err_t mb_alloc(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out) {
    uint32_t need;
    mb_crit_state_t cs;
    mb_blk_hdr_t *blk = NULL;
    mb_desc_t *d = NULL;
    uint8_t i;
    if (out != NULL) 
        *out = NULL;
    if (!g_core.initialized || (out == NULL)) 
        return MB_E_INVAL;
    need = (uint32_t)size + (uint32_t)headroom;     /* Widen to uint32_t to prevent uint16_t wraparound */
    if (need > 0xFFFFu) 
        return MB_E_OVERFLOW;

    MB_CRIT_ENTER(cs);
    if (g_core.desc_pool.free_cnt == 0u) {
        MB_CRIT_EXIT(cs);       /* No free descriptors; exit critical section */
        return MB_E_NODESC;
    }

    for (i = 0u; i < g_core.npools; i++) {
        mb_err_t err;
        if ((uint32_t)g_core.pools[i].blk_size < need) 
            continue;       /* Block too small; try next larger tier */
        if (((alloc_flags & MB_ALLOC_DMA) != 0u) &&
            ((g_core.pools[i].attr & MB_POOL_ATTR_DMA) == 0u)) 
            continue;       /* Skip non-DMA pool when DMA attribute is requested */
        err = mb_pool_alloc_blk(&g_core.pools[i], &g_core.pool_rts[i], alloc_flags, &blk);
        if (err == MB_OK) 
            break;
        if ((alloc_flags & MB_ALLOC_FALLBACK_UP) == 0u)     /* Only escalate to larger tiers if FALLBACK_UP is set */
            break;
    }

    if (blk == NULL) {      /* No suitable block available across all pools */
        MB_CRIT_EXIT(cs);
        return MB_E_NOMEM;
    }

    d = mb_desc_pool_pop(&g_core.desc_pool);    /* Pop buffer descriptor */
    if (d == NULL) {
        /* Roll back block allocation on unexpected descriptor exhaustion */
        (void)mb_pool_free_blk(&g_core.pools[blk->src_id], &g_core.pool_rts[blk->src_id], blk);
        MB_CRIT_EXIT(cs);
        return MB_E_NODESC;
    }
    MB_CRIT_EXIT(cs);

    d->next    = NULL;
    d->blk     = blk;
    d->off     = headroom;
    d->len     = size;
    d->tot_len = size;
    d->flags   = MB_DF_HEAD;
    d->state   = MB_STATE_OWNED;

    *out = d;
    return MB_OK;
}

void mb_free(mb_desc_t *head) {
    mb_desc_t *seg;
    if (head == NULL)   /* NULL is a no-op */
        return;
    if (!g_core.initialized || !mb_desc_is_valid_ptr(&g_core.desc_pool, head)) {        /* Validate descriptor pointer */
        mb_report_err(MB_E_INVAL, head, "mb_free");
        return;
    }
    if ((head->state != MB_STATE_OWNED) || ((head->flags & MB_DF_HEAD) == 0u)) {        /* Must be OWNED and a chain HEAD */
        mb_report_err(MB_E_STATE, head, "mb_free");
        return;
    }

    seg = head;
    while (seg != NULL) {   /* Free per segment with bounded critical section per iteration */
        mb_desc_t *next = seg->next;
        mb_blk_hdr_t *blk = seg->blk;
        mb_ext_free_fn_t ext_fn = NULL;
        uint8_t *ext_base = NULL;
        uint16_t ext_cap = 0u;
        void *ext_arg = NULL;
        mb_svc_notify_t notify = NULL;
        uint32_t notify_flags = 0u;
        mb_error_hook_t err_hook = NULL;
        mb_err_t err_code = MB_OK;
        const void *err_obj = NULL;
        const char *err_site = NULL;
        mb_crit_state_t cs;

        MB_CRIT_ENTER(cs);
        if ((blk != NULL) && (blk->src_id < g_core.npools)) {
            if (blk->ref_or_next > 0u) {    /* Decrement refcount; reclaim block only when it hits 0 */
                blk->ref_or_next--;
                if (blk->ref_or_next == 0u)
                    (void)mb_pool_free_blk(&g_core.pools[blk->src_id], &g_core.pool_rts[blk->src_id], blk);
            } else {
                g_core.err_cnt++;
                g_core.last_err = MB_E_STATE;
                err_hook = g_core.on_error;
                err_code = MB_E_STATE;
                err_obj  = blk;
                err_site = "mb_free_ref0";
            }
        } else if ((blk != NULL) && (blk->src_id == MB_SRC_EXT)) {
            mb_ext_t *ext = (mb_ext_t *)blk;
            if (blk->ref_or_next > 0u) {
                blk->ref_or_next--;
                if (blk->ref_or_next == 0u) {
                    if ((ext->free_fn == NULL) || !MB_IN_ISR() || ((blk->bflags & MB_BF_FREE_ISR_SAFE) != 0u)) {
                        ext_fn   = ext->free_fn;
                        ext_base = ext->base;
                        ext_cap  = ext->cap;
                        ext_arg  = ext->free_arg;
                        (void)mb_ext_pool_push(&g_core.ext_pool, ext);
                    } else {
                        /* Defer non-ISR-safe callback via intrusive reclaim_head (never overflows) */
                        blk->bflags        |= MB_BF_RECLAIM_PENDING;
                        ext->link           = g_core.reclaim_head;
                        g_core.reclaim_head = ext;
                        g_core.svc_flags   |= MB_SVC_RECLAIM_PENDING;
                        notify              = g_core.svc_notify;
                        notify_flags        = g_core.svc_flags;
                    }
                }
            } else {
                g_core.err_cnt++;
                g_core.last_err = MB_E_STATE;
                err_hook = g_core.on_error;
                err_code = MB_E_STATE;
                err_obj  = blk;
                err_site = "mb_free_ext_ref0";
            }
        }
        (void)mb_desc_pool_push(&g_core.desc_pool, seg);    /* Return descriptor to free list */
        MB_CRIT_EXIT(cs);

        /* Run error hook, external release callback, and service wakeup strictly outside critical section */
        if ((err_hook != NULL) && (err_code != MB_OK))
            err_hook(err_code, err_obj, err_site);
        if (ext_fn != NULL)
            ext_fn(ext_base, ext_cap, ext_arg);
        if (notify != NULL)
            notify(notify_flags);
        seg = next;
    }
}

/* Return pointer to valid payload start of seg */
uint8_t *mb_data(const mb_desc_t *seg) {
    uint8_t *base;
    uint16_t cap;
    if ((seg == NULL) || (seg->blk == NULL)) 
        return NULL;
    base = mb_blk_base(seg->blk);
    cap  = mb_blk_cap(seg->blk);
    if ((base == NULL) || (seg->off > cap)) 
        return NULL;
    return base + seg->off;
}

/* Return valid byte length of seg */
uint16_t mb_len(const mb_desc_t *seg) {
    return (seg != NULL) ? seg->len : 0u;
}

uint16_t mb_tot_len(const mb_desc_t *buf) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) /* tot_len is valid only on HEAD segments */
        return 0u;
    return buf->tot_len;
}

uint16_t mb_headroom(const mb_desc_t *seg) {
    if (!mb_is_writable(seg))    /* Return 0 when non-writable to prevent unsafe expansion */
        return 0u;
    return seg->off;
}

uint16_t mb_tailroom(const mb_desc_t *seg) {
    uint16_t cap;
    uint32_t used;
    if (!mb_is_writable(seg)) 
        return 0u;
    cap  = mb_blk_cap(seg->blk);
    used = (uint32_t)seg->off + (uint32_t)seg->len;
    return (used < (uint32_t)cap) ? (uint16_t)((uint32_t)cap - used) : 0u;
}

/* Expand view toward the front (prepend protocol header in headroom; requires writable) */
mb_err_t mb_push(mb_desc_t *buf, uint16_t n, uint8_t **out_data) {
    mb_err_t err;
    if (out_data != NULL) 
        *out_data = NULL;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    err = mb_check_writable(buf);   /* Expansion touches memory outside current view */
    if (err != MB_OK) 
        return err;
    if (buf->off < n) 
        return MB_E_NOROOM;
    if (((uint32_t)buf->tot_len + (uint32_t)n) > 0xFFFFu) 
        return MB_E_OVERFLOW;

    buf->off     = (uint16_t)(buf->off - n);
    buf->len     = (uint16_t)(buf->len + n);
    buf->tot_len = (uint16_t)(buf->tot_len + n);
    if (out_data != NULL) 
        *out_data = mb_data(buf);
    return MB_OK;
}

/* Shrink view from the front (strip header; safe even on shared or read-only views) */
mb_err_t mb_pull(mb_desc_t *buf, uint16_t n) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    if (buf->len < n) 
        return MB_E_RANGE;

    buf->off     = (uint16_t)(buf->off + n);
    buf->len     = (uint16_t)(buf->len - n);
    buf->tot_len = (uint16_t)(buf->tot_len - n);
    return MB_OK;
}

/* Expand view at the tail of a single- or multi-segment chain (requires writable tail segment) */
mb_err_t mb_put(mb_desc_t *buf, uint16_t n, uint8_t **out_tail) {
    mb_desc_t *last;
    mb_err_t err;
    uint8_t *old_end;

    if (out_tail != NULL)
        *out_tail = NULL;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return MB_E_INVAL;

    last = buf;
    while (last->next != NULL)
        last = last->next;

    err = mb_check_writable(last);
    if (err != MB_OK)
        return err;
    if (mb_tailroom(last) < n)
        return MB_E_NOROOM;
    if (((uint32_t)buf->tot_len + (uint32_t)n) > 0xFFFFu)
        return MB_E_OVERFLOW;

    old_end      = mb_data(last) + last->len; /* Capture tail start before incrementing len */
    last->len    = (uint16_t)(last->len + n);
    buf->tot_len = (uint16_t)(buf->tot_len + n);
    if (out_tail != NULL)
        *out_tail = old_end;
    return MB_OK;
}

/* Shrink only a single-segment view, including shared or read-only views. */
mb_err_t mb_trim(mb_desc_t *buf, uint16_t new_len) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->next != NULL))
        return MB_E_INVAL;
    if (new_len > buf->tot_len) 
        return MB_E_RANGE;

    buf->len     = new_len;
    buf->tot_len = new_len;
    return MB_OK;
}

/* Advance headroom reservation on an empty single-segment writable buffer (len == 0) */
mb_err_t mb_reserve(mb_desc_t *buf, uint16_t n) {
    mb_err_t err;
    uint16_t cap;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED) || (buf->next != NULL))
        return MB_E_INVAL;
    if (buf->len != 0u) 
        return MB_E_STATE;
    err = mb_check_writable(buf);
    if (err != MB_OK) 
        return err;
    cap = mb_blk_cap(buf->blk);
    if (((uint32_t)buf->off + (uint32_t)n) > (uint32_t)cap) 
        return MB_E_NOROOM;

    buf->off = (uint16_t)(buf->off + n);
    return MB_OK;
}

/* Shared internal primitive: pop a new descriptor sharing seg->blk (reused by split/clone/slice) */
mb_err_t mb_seg_dup_raw(const mb_desc_t *seg, uint16_t off, uint16_t len, uint8_t flags, mb_desc_t **out) {
    mb_crit_state_t cs;
    mb_desc_t *d;
    mb_blk_hdr_t *blk;

    if (out != NULL)
        *out = NULL;
    if (!g_core.initialized || (seg == NULL) || (seg->blk == NULL) || (out == NULL))
        return MB_E_INVAL;
    blk = seg->blk;
    if ((blk->bflags & MB_BF_DEV_OWNED) != 0u)  /* Reject adding shared refs to DMA-owned RX blocks */
        return MB_E_BUSY;

    MB_CRIT_ENTER(cs);
    d = mb_desc_pool_pop(&g_core.desc_pool);
    if (d == NULL) {
        MB_CRIT_EXIT(cs);
        return MB_E_NODESC;
    }
    if (blk->ref_or_next == 0xFFFFu) {  /* Guard against uint16_t refcount wraparound */
        (void)mb_desc_pool_push(&g_core.desc_pool, d);
        MB_CRIT_EXIT(cs);
        return MB_E_OVERFLOW;
    }
    blk->ref_or_next++;
    MB_CRIT_EXIT(cs);

    d->next    = NULL;
    d->blk     = blk;
    d->off     = off;
    d->len     = len;
    d->tot_len = 0u;
    d->flags   = flags;
    d->state   = MB_STATE_OWNED;

    *out = d;
    return MB_OK;
}
