#include "mb_ext.h"

#include "mb_buf.h"
#include "mb_port.h"

#include <string.h>

/*
 * @file    mb_ext.c
 * @brief   External memory control objects & deferred reclamation (spec sections 4.4, 4.6, 5.5; task T09).
 *
 * Purpose:
 *   Allows MiniBuf descriptors to reference memory outside built-in fixed pools
 *   (e.g. Flash ROM constants, SDRAM buffers, vendor RX DMA rings) without copying payload bytes.
 *   When the last reference drops to 0 in ISR context and free_fn is not ISR-safe, the control
 *   object is pushed onto the intrusive reclaim_head list (zero allocation, never overflows) and
 *   drained later in task context by mb_service().
 *
 * Provided API:
 *   - mb_ext_pool_init()    Initialize static mb_ext_t pool into an intrusive LIFO free list.
 *   - mb_ext_is_valid_ptr() Validate alignment and bounds of an mb_ext_t pointer via uintptr_t.
 *   - mb_ext_pool_pop()     Pop one free mb_ext_t object (caller holds critical section).
 *   - mb_ext_pool_push()    Return an mb_ext_t object to the free list (detects double-free).
 *   - mb_attach_ext()       Wrap external (base, cap) into a HEAD descriptor (atomic desc+ext pop).
 *   - mb_service()          Drain reclaim_head in task context and invoke deferred free_fn callbacks.
 *
 * Key invariants & design notes:
 *   - mb_ext_t.hdr sits at offset 0 (static assert), so desc->blk points to &ext->hdr seamlessly.
 *   - Allowed attach flags whitelist: RO | DMA | CACHED | DEV_OWNED | FREE_ISR_SAFE.
 *   - free_fn() is NEVER executed inside a critical section, and non-ISR-safe callbacks are
 *     NEVER executed inside an ISR.
 *   - Notice mb_init() treats ext_storage == NULL / ext_count == 0 as valid ("ext disabled")
 *     so existing pool-only applications incur zero RAM overhead.
 */

mb_err_t mb_ext_pool_init(mb_ext_pool_t *pool, mb_ext_t *storage, uint16_t count) {
    uint16_t i;
    if ((pool == NULL) || (storage == NULL) || (count == 0u))
        return MB_E_INVAL;
    memset(pool, 0, sizeof(*pool));
    memset(storage, 0, (size_t)count * sizeof(mb_ext_t));

    /* Chain storage[0] -> storage[1] -> ... -> storage[count - 1] -> NULL via intrusive link */
    for (i = 0u; i < count; i++) {
        storage[i].hdr.src_id      = MB_SRC_EXT;
        storage[i].hdr.bflags      = (uint8_t)(MB_BF_EXT | MB_BF_FREE);
        storage[i].hdr.ref_or_next = 0u;
        storage[i].link            = (i + 1u < count) ? &storage[i + 1u] : NULL;
    }

    pool->storage   = storage;
    pool->free_head = &storage[0];
    pool->count     = count;
    pool->free_cnt  = count;
    pool->min_free  = count;
    return MB_OK;
}

bool mb_ext_is_valid_ptr(const mb_ext_pool_t *pool, const mb_ext_t *ext) {
    uintptr_t start;
    uintptr_t addr;
    uintptr_t span;
    uintptr_t off;
    if ((pool == NULL) || (pool->storage == NULL) || (pool->count == 0u) || (ext == NULL))
        return false;

    /* Use uintptr_t to avoid undefined behavior when checking unrelated/wild pointers */
    start = (uintptr_t)pool->storage;
    addr  = (uintptr_t)ext;
    span  = (uintptr_t)pool->count * sizeof(mb_ext_t);

    if (addr < start)
        return false;
    off = addr - start;
    if (off >= span)
        return false;
    return ((off % sizeof(mb_ext_t)) == 0u);
}

mb_ext_t *mb_ext_pool_pop(mb_ext_pool_t *pool) {
    mb_ext_t *head;
    if ((pool == NULL) || (pool->free_head == NULL))
        return NULL;
    head = pool->free_head;
    pool->free_head = head->link;

    head->link            = NULL;
    head->hdr.src_id      = MB_SRC_EXT;
    head->hdr.bflags      = MB_BF_EXT;
    head->hdr.ref_or_next = 1u;

    if (pool->free_cnt > 0u) {
        pool->free_cnt--;
        if (pool->free_cnt < pool->min_free)
            pool->min_free = pool->free_cnt;
    }
    return head;
}

mb_err_t mb_ext_pool_push(mb_ext_pool_t *pool, mb_ext_t *ext) {
    if (!mb_ext_is_valid_ptr(pool, ext))
        return MB_E_INVAL;
    if ((ext->hdr.bflags & MB_BF_FREE) != 0u)   /* Reject double-free */
        return MB_E_STATE;

    ext->base            = NULL;
    ext->cap             = 0u;
    ext->free_fn         = NULL;
    ext->free_arg        = NULL;
    ext->hdr.src_id      = MB_SRC_EXT;
    ext->hdr.bflags      = (uint8_t)(MB_BF_EXT | MB_BF_FREE);
    ext->hdr.ref_or_next = 0u;

    ext->link       = pool->free_head;
    pool->free_head = ext;
    if (pool->free_cnt < pool->count)
        pool->free_cnt++;
    return MB_OK;
}

mb_err_t mb_attach_ext(void *base, uint16_t cap, uint16_t off, uint16_t len,
                       uint8_t bflags, mb_ext_free_fn_t free_fn, void *free_arg, mb_desc_t **out) {
    mb_core_t *core = mb_core_get_mut();
    mb_crit_state_t cs;
    mb_desc_t *d;
    mb_ext_t *ext;
    uint8_t clean_flags;

    if (out != NULL)
        *out = NULL;
    if (!core->initialized || (out == NULL) || ((cap > 0u) && (base == NULL)))
        return MB_E_INVAL;
    if (((uint32_t)off + (uint32_t)len) > (uint32_t)cap)
        return MB_E_RANGE;

    /* Strip disallowed bits (FREE / RECLAIM_PENDING) and force MB_BF_EXT */
    clean_flags = (uint8_t)(bflags & (MB_BF_RO | MB_BF_DMA | MB_BF_CACHED |
                                      MB_BF_DEV_OWNED | MB_BF_FREE_ISR_SAFE));
    clean_flags |= MB_BF_EXT;

    MB_CRIT_ENTER(cs);
    d = mb_desc_pool_pop(&core->desc_pool);
    if (d == NULL) {
        MB_CRIT_EXIT(cs);
        return MB_E_NODESC;
    }
    ext = mb_ext_pool_pop(&core->ext_pool);
    if (ext == NULL) {
        (void)mb_desc_pool_push(&core->desc_pool, d); /* Atomic rollback */
        MB_CRIT_EXIT(cs);
        return MB_E_NOMEM;
    }
    MB_CRIT_EXIT(cs);

    ext->hdr.src_id      = MB_SRC_EXT;
    ext->hdr.bflags      = clean_flags;
    ext->hdr.ref_or_next = 1u;
    ext->base            = (uint8_t *)base;
    ext->cap             = cap;
    ext->free_fn         = free_fn;
    ext->free_arg        = free_arg;
    ext->link            = NULL;

    d->next    = NULL;
    d->blk     = &ext->hdr;
    d->off     = off;
    d->len     = len;
    d->tot_len = len;
    d->flags   = MB_DF_HEAD;
    d->state   = MB_STATE_OWNED;

    *out = d;
    return MB_OK;
}

uint16_t mb_service(uint16_t max_items) {
    mb_core_t *core = mb_core_get_mut();
    uint16_t drained = 0u;

    if (!core->initialized || MB_IN_ISR())
        return 0u;  /* Never execute deferred callbacks in ISR context */

    while ((max_items == 0u) || (drained < max_items)) {
        mb_ext_t *ext;
        mb_ext_free_fn_t fn = NULL;
        uint8_t *base = NULL;
        uint16_t cap = 0u;
        void *arg = NULL;
        mb_crit_state_t cs;

        MB_CRIT_ENTER(cs);
        ext = core->reclaim_head;
        if (ext == NULL) {
            core->svc_flags &= ~MB_SVC_RECLAIM_PENDING;
            MB_CRIT_EXIT(cs);
            break;
        }
        core->reclaim_head = ext->link;
        ext->link = NULL;
        if (core->reclaim_head == NULL)
            core->svc_flags &= ~MB_SVC_RECLAIM_PENDING;

        /* Copy callback context and recycle mb_ext_t before releasing critical section */
        fn   = ext->free_fn;
        base = ext->base;
        cap  = ext->cap;
        arg  = ext->free_arg;
        (void)mb_ext_pool_push(&core->ext_pool, ext);
        MB_CRIT_EXIT(cs);

        if (fn != NULL)
            fn(base, cap, arg);
        drained++;
    }
    return drained;
}
