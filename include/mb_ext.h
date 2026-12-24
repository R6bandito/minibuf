#ifndef MB_EXT_H
#define MB_EXT_H

#include "mb_cfg.h"
#include "mb_desc.h"
#include "mb_types.h"

/*
 * Phase 3 Step 1: External memory control objects & deferred reclamation (spec sections 4.4, 4.6, 5.5; task T09).
 *
 * Layering note:
 *   mb_ext.h intentionally depends only on mb_types.h / mb_desc.h / mb_cfg.h (not mb_buf.h)
 *   so mb_buf.h can embed mb_ext_pool_t directly inside mb_core_t with zero circular includes.
 *
 * Key layout invariant:
 *   `hdr` MUST remain the first member (offset 0) of mb_ext_t so a descriptor's `blk` pointer
 *   can uniformly point to `&ext->hdr` and cast back to `(mb_ext_t *)blk` when src_id == MB_SRC_EXT.
 */

typedef struct mb_ext {
    mb_blk_hdr_t     hdr;       /* Common 4B header at offset 0: src_id=MB_SRC_EXT, bflags|=MB_BF_EXT */
    uint8_t         *base;      /* External backing storage start address (Flash/SDRAM/DMA ring) */
    uint16_t         cap;       /* Total usable capacity in bytes (0..65535) */
    uint16_t         reserved;  /* Explicit padding for deterministic alignment */
    mb_ext_free_fn_t free_fn;   /* Optional release callback (NULL for Flash/static ROM) */
    void            *free_arg;  /* Opaque owner context passed back to free_fn */
    struct mb_ext   *link;      /* Intrusive link: free list when idle, reclaim list when pending */
} mb_ext_t;

MB_STATIC_ASSERT(offsetof(mb_ext_t, hdr) == 0u, mb_ext_hdr_at_offset_zero);

typedef struct mb_ext_pool {
    mb_ext_t *storage;          /* Static backing array of mb_ext_t control objects */
    mb_ext_t *free_head;        /* Intrusive LIFO free list head */
    uint16_t  count;            /* Total objects in storage */
    uint16_t  free_cnt;         /* Currently available objects */
    uint16_t  min_free;         /* Historical low-water mark */
} mb_ext_pool_t;

/* Low-level external control object pool helpers (caller holds critical section) */
mb_err_t  mb_ext_pool_init(mb_ext_pool_t *pool, mb_ext_t *storage, uint16_t count);
bool      mb_ext_is_valid_ptr(const mb_ext_pool_t *pool, const mb_ext_t *ext);
mb_ext_t *mb_ext_pool_pop(mb_ext_pool_t *pool);
mb_err_t  mb_ext_pool_push(mb_ext_pool_t *pool, mb_ext_t *ext);

/*
 * Attach an external memory region (Flash constant, SDRAM, driver DMA buffer) as a MiniBuf HEAD.
 * - Allocates 1 descriptor + 1 mb_ext_t atomically in internal RAM; external payload is untouched.
 * - On error, caller retains full ownership of base.
 * - Allowed bflags subset: MB_BF_RO | MB_BF_DMA | MB_BF_CACHED | MB_BF_DEV_OWNED | MB_BF_FREE_ISR_SAFE.
 */
mb_err_t mb_attach_ext(void *base, uint16_t cap, uint16_t off, uint16_t len,
                       uint8_t bflags, mb_ext_free_fn_t free_fn, void *free_arg,
                       mb_desc_t **out);

/*
 * Drain deferred external reclaim requests in task context.
 * - Detaches up to max_items (0 = drain all) from reclaim_head inside a short critical section,
 *   then invokes free_fn() outside the critical section and returns each mb_ext_t to ext_pool.
 * - Returns the number of reclaimed objects (0 if called from ISR or queue is empty).
 */
uint16_t mb_service(uint16_t max_items);

#endif /* MB_EXT_H */