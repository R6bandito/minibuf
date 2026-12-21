#ifndef MB_DESC_H
#define MB_DESC_H

#include "mb_pool.h"
#include "mb_types.h"

/*
 * Buffer descriptor (view object; spec section 4.2).
 *
 * Size note:
 * - On 32-bit MCUs (4-byte pointers): sizeof(mb_desc_t) == 16 bytes.
 * - On 64-bit hosts (8-byte pointers): sizeof(mb_desc_t) == 24 bytes.
 *
 * Ownership rule: descriptors are exclusively owned and never ref-counted;
 * reference counting lives on the underlying data block referenced by blk.
 */
typedef struct mb_desc {
    struct mb_desc *next;    /* Allocated: next segment in chain; free: next free descriptor */
    mb_blk_hdr_t   *blk;     /* Backing data block header (non-NULL when allocated) */
    uint16_t        off;     /* Data start offset relative to block base (headroom) */
    uint16_t        len;     /* Valid byte length of this segment */
    uint16_t        tot_len; /* Total chain length (valid only on the HEAD segment) */
    uint8_t         flags;   /* MB_DF_* flags */
    uint8_t         state;   /* MB_STATE_* magic value */
} mb_desc_t;

/* Descriptor pool (intrusive pointer free list) */
typedef struct mb_desc_pool {
    mb_desc_t *storage;      /* Static backing array base address */
    mb_desc_t *free_head;    /* Free list head pointer */
    uint16_t   total;        /* Total number of descriptors */
    uint16_t   free_cnt;     /* Current number of free descriptors */
    uint16_t   min_free;     /* Historical minimum free watermark */
} mb_desc_pool_t;

mb_err_t mb_desc_pool_init(mb_desc_pool_t *dp, mb_desc_t *storage, uint16_t count);

mb_desc_t *mb_desc_pool_pop(mb_desc_pool_t *dp);

mb_err_t mb_desc_pool_push(mb_desc_pool_t *dp, mb_desc_t *d);

bool mb_desc_is_valid_ptr(const mb_desc_pool_t *dp, const mb_desc_t *d);

#endif /* MB_DESC_H */
