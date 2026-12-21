#ifndef MB_POOL_H
#define MB_POOL_H

#include "mb_cfg.h"
#include "mb_types.h"

/*
 * Out-of-band data block control header (4 bytes; spec section 4.3).
 *
 * Maps 1:1 by index to payload blocks: ctrl[i] <--> base + i * blk_size.
 * - When free (MB_BF_FREE set): ref_or_next stores the next free block index (MB_FREE_END = tail).
 * - When allocated: ref_or_next stores the reference count (1..65535).
 */
typedef struct mb_blk_hdr {
    uint16_t ref_or_next;
    uint8_t  src_id;
    uint8_t  bflags;
} mb_blk_hdr_t;

MB_STATIC_ASSERT(sizeof(mb_blk_hdr_t) == 4, blk_hdr_must_be_4_bytes);

/* Fixed-size block pool configuration (read-only; may reside in Flash on MCUs) */
typedef struct mb_pool_cfg {
    uint8_t      *base;      /* Payload memory region base address */
    mb_blk_hdr_t *ctrl;      /* Out-of-band control table base (length = count) */
    uint16_t      blk_size;  /* Size of a single payload block in bytes */
    uint16_t      count;     /* Number of blocks (must be < MB_FREE_END) */
    uint8_t       attr;      /* MB_POOL_ATTR_* flags */
    uint8_t       src_id;    /* Pool index/source ID (0..N-1) */
} mb_pool_cfg_t;

/* Fixed-size block pool runtime state (resides in RAM) */
typedef struct mb_pool_rt {
    uint16_t free_head;      /* Free list head index (MB_FREE_END when empty) */
    uint16_t free_cnt;       /* Current number of free blocks */
    uint16_t min_free;       /* Historical minimum free watermark */
    uint16_t reserve;        /* Reserved watermark: normal allocations cannot dip below this */
    uint32_t fail_cnt;       /* Allocation failure counter */
    uint32_t alloc_cnt;      /* Cumulative successful allocation counter */
} mb_pool_rt_t;

mb_err_t mb_pool_init(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint16_t reserve);

mb_err_t mb_pool_alloc_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint8_t alloc_flags, mb_blk_hdr_t **out_hdr);

mb_err_t mb_pool_free_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, mb_blk_hdr_t *hdr);

uint8_t *mb_pool_blk_base(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr);

uint16_t mb_pool_blk_index(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr);

mb_blk_hdr_t *mb_pool_hdr_from_addr(const mb_pool_cfg_t *cfg, const void *addr);

#endif /* MB_POOL_H */
