#include "mb_pool.h"

/*
 * @file    mb_pool.c
 * @brief   Out-of-band fixed-size block pool engine (spec sections 3.2, 3.5, 3.7, 4.3, 4.5).
 *
 * Purpose:
 *   Manages a single static fixed-size payload pool paired 1:1 with an out-of-band
 *   control table (ctrl[count]). Handles O(1) block allocation/reclamation and
 *   bidirectional index/address translation without knowing about headroom or chains.
 *
 * Provided API:
 *   - mb_pool_init()          Validate config, map persistent flags, build index free list.
 *   - mb_pool_alloc_blk()     O(1) LIFO pop with reserve-watermark check and min_free tracking.
 *   - mb_pool_free_blk()      Range/alignment check, double-free rejection, O(1) LIFO push.
 *   - mb_pool_blk_index()     Resolve ctrl header pointer to pool block index (safe via uintptr_t).
 *   - mb_pool_blk_base()      Resolve ctrl header pointer to payload block start address.
 *   - mb_pool_hdr_from_addr() Map any address inside a payload block back to its ctrl header.
 *
 * Key invariants & design notes:
 *   - Metadata is never written inside payload blocks (safe for DMA / D-Cache regions).
 *   - ctrl[i].ref_or_next is mutually exclusive: next free index when MB_BF_FREE is set
 *     (MB_FREE_END = tail), or reference count (1..65535) when allocated.
 *   - Static attributes (MB_BF_DMA / MB_BF_CACHED) are copied from cfg->attr during init
 *     and preserved across all alloc/free cycles; only FREE and DEV_OWNED toggle.
 *   - Normal allocations cannot consume the last rt->reserve blocks unless
 *     MB_ALLOC_PRIO_CRITICAL is set (prevents TX bursts from starving RX refill).
 */

/* Map pool attributes (MB_POOL_ATTR_*) to persistent block flags (MB_BF_*) */
static uint8_t pool_attr_to_bflags(uint8_t attr) {
    uint8_t bf = 0u;
    if ((attr & MB_POOL_ATTR_DMA) != 0u) 
        bf |= MB_BF_DMA;
    if ((attr & MB_POOL_ATTR_CACHED) != 0u) 
        bf |= MB_BF_CACHED;
    return bf;
}

MB_STATIC_ASSERT(((MB_DMA_CACHE_LINE) == 0u) ||
                 (((MB_DMA_CACHE_LINE) & ((MB_DMA_CACHE_LINE) - 1u)) == 0u),
                 dma_cache_line_pow2);

mb_err_t mb_pool_init(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint16_t reserve) {
    uint8_t static_bf;
    uint16_t i;
    if ((cfg == NULL) || (rt == NULL) || (cfg->base == NULL) || (cfg->ctrl == NULL) || (cfg->blk_size == 0u) ||
            (cfg->count == 0u) || (cfg->count >= MB_FREE_END) || (reserve > cfg->count)) 
        return MB_E_INVAL;

#if (MB_DMA_CACHE_LINE > 0u)
    if ((cfg->attr & MB_POOL_ATTR_DMA) != 0u) {
        uintptr_t mask = (uintptr_t)((uint32_t)MB_DMA_CACHE_LINE - 1u);
        if ((((uintptr_t)cfg->base & mask) != 0u) || (((uintptr_t)cfg->blk_size & mask) != 0u))
            return MB_E_INVAL;
    }
#endif

    static_bf = pool_attr_to_bflags(cfg->attr);     /* Persistent block attribute flags */

    for (i = 0u; i < cfg->count; i++) {             /* Build out-of-band index free list */
        cfg->ctrl[i].ref_or_next = ((uint32_t)i + 1u < (uint32_t)cfg->count)
                                        ? (uint16_t)(i + 1u) : MB_FREE_END;
        cfg->ctrl[i].src_id      = cfg->src_id;
        cfg->ctrl[i].bflags      = (uint8_t)(MB_BF_FREE | static_bf);
    }

    rt->free_head = 0u;         /* Initialize runtime pool state */
    rt->free_cnt  = cfg->count;
    rt->min_free  = cfg->count;
    rt->reserve   = reserve;
    rt->fail_cnt  = 0u;
    rt->alloc_cnt = 0u;
    return MB_OK;
}

mb_err_t mb_pool_alloc_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint8_t alloc_flags, mb_blk_hdr_t **out_hdr) {
    uint16_t idx;
    mb_blk_hdr_t *hdr;
    if (out_hdr != NULL)    /* Always clear output pointer first on any failure path */
        *out_hdr = NULL;
    if ((cfg == NULL) || (rt == NULL) || (cfg->ctrl == NULL) || (out_hdr == NULL)) 
        return MB_E_INVAL;
    if (((alloc_flags & MB_ALLOC_PRIO_CRITICAL) == 0u) && (rt->free_cnt <= rt->reserve)) {
        rt->fail_cnt++;         /* Normal requests cannot consume reserved watermark blocks */
        return MB_E_NOMEM;
    }

    /* Empty pool check (also guards against a corrupted free_head index) */
    if ((rt->free_head == MB_FREE_END) ||
        (rt->free_cnt == 0u) ||
        (rt->free_head >= cfg->count)) {
        rt->fail_cnt++;
        return MB_E_NOMEM;
    }

    /* O(1) pop from free list head and update runtime counters/watermark */
    idx = rt->free_head;
    hdr = &cfg->ctrl[idx];
    rt->free_head = hdr->ref_or_next;
    rt->free_cnt--;
    if (rt->free_cnt < rt->min_free) 
        rt->min_free = rt->free_cnt;    /* Update minimum free watermark */
    rt->alloc_cnt++;

    /* Transition to allocated: store ref=1 and clear FREE while preserving DMA/CACHED */
    hdr->ref_or_next = 1u;
    hdr->bflags &= (uint8_t)~MB_BF_FREE;
    *out_hdr = hdr;
    return MB_OK;
}

mb_err_t mb_pool_free_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, mb_blk_hdr_t *hdr) {
    uint16_t idx;
    if ((cfg == NULL) || (rt == NULL) || (hdr == NULL)) 
        return MB_E_INVAL;
    idx = mb_pool_blk_index(cfg, hdr);      /* Resolve block index and validate pointer */
    if (idx == MB_FREE_END) 
        return MB_E_INVAL;
    if ((hdr->bflags & MB_BF_FREE) != 0u)   /* Reject double-free */
        return MB_E_STATE;
    if (rt->free_cnt >= cfg->count)         /* Free count must never exceed total count */
        return MB_E_STATE;

    /* LIFO push onto free list head */
    hdr->ref_or_next = rt->free_head;
    rt->free_head    = idx;
    hdr->bflags     |= MB_BF_FREE;
    hdr->bflags     &= (uint8_t)~MB_BF_DEV_OWNED;   /* Preserve static DMA/CACHED flags */
    rt->free_cnt++;
    return MB_OK;
}

uint16_t mb_pool_blk_index(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr) {
    uintptr_t base_addr;
    uintptr_t end_addr;
    uintptr_t p;
    uintptr_t offset;

    if ((cfg == NULL) || (cfg->ctrl == NULL) || (hdr == NULL)) 
        return MB_FREE_END;

    /* Use uintptr_t for range/alignment checks to avoid UB on foreign pointers */
    base_addr = (uintptr_t)cfg->ctrl;
    end_addr  = base_addr + (size_t)cfg->count * sizeof(mb_blk_hdr_t);
    p         = (uintptr_t)hdr;

    if ((p < base_addr) || (p >= end_addr)) 
        return MB_FREE_END;
    offset = p - base_addr;
    if ((offset % sizeof(mb_blk_hdr_t)) != 0u) 
        return MB_FREE_END;
    return (uint16_t)(offset / sizeof(mb_blk_hdr_t));
}

uint8_t *mb_pool_blk_base(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr) {
    uint16_t idx;
    idx = mb_pool_blk_index(cfg, hdr);          /* Resolve validated block index */
    if ((idx == MB_FREE_END) || (cfg->base == NULL)) 
        return NULL;
    return cfg->base + (size_t)idx * (size_t)cfg->blk_size;
}

mb_blk_hdr_t *mb_pool_hdr_from_addr(const mb_pool_cfg_t *cfg, const void *addr) {
    uintptr_t base_addr;
    uintptr_t p;
    size_t total_bytes;
    size_t idx;
    if ((cfg == NULL) || (cfg->base == NULL) || (cfg->ctrl == NULL) ||
            (cfg->blk_size == 0u) || (addr == NULL)) 
        return NULL;
    base_addr   = (uintptr_t)cfg->base;
    p           = (uintptr_t)addr;
    total_bytes = (size_t)cfg->count * (size_t)cfg->blk_size;
    if ((p < base_addr) || ((p - base_addr) >= total_bytes)) 
        return NULL;

    idx = (size_t)((p - base_addr) / (uintptr_t)cfg->blk_size);
    return &cfg->ctrl[idx];
}
