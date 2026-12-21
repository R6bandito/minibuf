#include "mb_desc.h"

/*
 * @file    mb_desc.c
 * @brief   Buffer descriptor pool manager (spec sections 3.5, 4.2).
 *
 * Purpose:
 *   Manages a static pool of exclusively owned buffer descriptors (view objects).
 *   Descriptors describe a slice (blk, off, len) and chain link (next) over backing
 *   blocks, enabling zero-copy sharing with independent per-view offsets.
 *
 * Provided API:
 *   - mb_desc_pool_init()    Link storage[0..count-1] into an intrusive LIFO free list.
 *   - mb_desc_is_valid_ptr() Check address range and struct alignment via uintptr_t.
 *   - mb_desc_pool_pop()     O(1) LIFO pop, update min_free, mark state = MB_STATE_OWNED.
 *   - mb_desc_pool_push()    Validate pointer, reject double-free, clear fields, LIFO push.
 *
 * Key invariants & design notes:
 *   - Descriptors reside in fast SRAM and safely reuse next for the free list
 *     (zero extra node overhead; cannot run out of list wrapper nodes).
 *   - Descriptors are never ref-counted; reference counting lives on mb_blk_hdr_t.
 *   - Non-contiguous state magic values (FREE=0x00, OWNED=0x5A, QUEUED=0xC3, DEV=0x96)
 *     help catch double-free, wild pointers, and memory corruption.
 */

mb_err_t mb_desc_pool_init(mb_desc_pool_t *dp, mb_desc_t *storage, uint16_t count) {
    uint16_t i;
    if ((dp == NULL) || (storage == NULL) || (count == 0u)) 
        return MB_E_INVAL;

    for (i = 0u; i < count; i++) {
        storage[i].next    = ((uint32_t)i + 1u < (uint32_t)count) ? &storage[i + 1u] : NULL;    /* Last descriptor terminates with NULL */
        storage[i].blk     = NULL;
        storage[i].off     = 0u;
        storage[i].len     = 0u;
        storage[i].tot_len = 0u;
        storage[i].flags   = 0u;
        storage[i].state   = MB_STATE_FREE;
    }

    dp->storage   = storage;
    dp->free_head = &storage[0];
    dp->total     = count;
    dp->free_cnt  = count;
    dp->min_free  = count;

    return MB_OK;
}

bool mb_desc_is_valid_ptr(const mb_desc_pool_t *dp, const mb_desc_t *d) {
    uintptr_t base_addr;
    uintptr_t end_addr;
    uintptr_t p;
    if ((dp == NULL) || (dp->storage == NULL) || (d == NULL)) 
        return false;

    base_addr = (uintptr_t)dp->storage;     /* Use uintptr_t to avoid UB on wild pointer comparisons */
    end_addr  = base_addr + (size_t)dp->total * sizeof(mb_desc_t);
    p         = (uintptr_t)d;
    if ((p < base_addr) || (p >= end_addr)) 
        return false;

    return (((p - base_addr) % sizeof(mb_desc_t)) == 0u);
}

mb_desc_t *mb_desc_pool_pop(mb_desc_pool_t *dp) {
    mb_desc_t *d;
    if ((dp == NULL) || (dp->free_head == NULL) || (dp->free_cnt == 0u)) 
        return NULL;    /* Empty pool or invalid pointer */

    /* O(1) pop from intrusive free list head and update minimum free watermark */
    d = dp->free_head;
    dp->free_head = d->next;
    dp->free_cnt--;
    if (dp->free_cnt < dp->min_free) 
        dp->min_free = dp->free_cnt;
    d->next  = NULL;        /* Detach from free list and mark as OWNED */
    d->state = MB_STATE_OWNED;

    return d;
}

mb_err_t mb_desc_pool_push(mb_desc_pool_t *dp, mb_desc_t *d) {
    if (!mb_desc_is_valid_ptr(dp, d))       /* Reject wild or misaligned pointers */
        return MB_E_INVAL;
    if (d->state == MB_STATE_FREE)          /* Reject double-free */
        return MB_E_STATE;
    if (dp->free_cnt >= dp->total)          /* Free count must never exceed total */
        return MB_E_STATE;

    d->blk     = NULL;      /* Clear stale fields before returning to free list */
    d->off     = 0u;
    d->len     = 0u;
    d->tot_len = 0u;
    d->flags   = 0u;
    d->state   = MB_STATE_FREE;

    d->next       = dp->free_head;      /* LIFO push onto intrusive free list */
    dp->free_head = d;
    dp->free_cnt++;
    return MB_OK;
}
