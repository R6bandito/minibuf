#ifndef MB_CHAIN_H
#define MB_CHAIN_H

#include "mb_buf.h"
#include "mb_types.h"

/*
 * Phase 2 Step 1: Multi-segment chain operations (spec sections 3.7, 5.4, 5.5, 7.5; task T05).
 *
 * Ownership conventions:
 *   - [borrow]  Read-only traversal/access; non-HEAD segments must not be passed to mb_free().
 *   - [consume] Ownership transfers to target chain on MB_OK only; stays with caller on error.
 *   - [produce] Newly created HEAD chain whose ownership transfers to the caller.
 *   - [modify]  Modifies the caller-owned HEAD chain in place.
 */

/* --- Chain traversal helpers (borrowed) --- */

/* Return the first segment of a chain (NULL if buf is NULL) */
mb_desc_t *mb_seg_first(const mb_desc_t *buf);

/* Return the next segment after seg (NULL if seg is NULL or tail) */
mb_desc_t *mb_seg_next(const mb_desc_t *seg);

/* Count total segments in the chain (0 if buf is NULL) */
uint16_t mb_seg_count(const mb_desc_t *buf);

/* --- Transactional multi-segment allocation --- */

/*
 * Allocate a buffer chain holding logical length size with headroom reserved before the head segment.
 * - Only the head segment reserves headroom, sets MB_DF_HEAD, and stores tot_len.
 * - All-or-nothing: rolls back all allocated segments on failure (never returns a partial chain).
 */
mb_err_t mb_alloc_chain(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out);

/* --- Zero-copy concatenation, splitting, and prepending --- */

/*
 * Append tail onto the end of head (zero payload copy).
 * - On MB_OK: clears tail's MB_DF_HEAD, adds tail->tot_len to head->tot_len, consumes tail.
 * - On error (e.g. self-cat, non-HEAD, u16 overflow): both chains remain unchanged.
 */
mb_err_t mb_cat(mb_desc_t *head, mb_desc_t *tail);

/*
 * Split head at logical offset at (0 < at < tot_len):
 * - head retains the first at bytes; *tail_out [produce] receives the remainder with MB_DF_HEAD.
 * - Segment-boundary split: unlinks directly (zero copy, zero sharing).
 * - Mid-block split: allocates a new descriptor sharing seg->blk and increments ref under crit section.
 */
mb_err_t mb_split(mb_desc_t *head, uint16_t at, mb_desc_t **tail_out);

/*
 * Zero-copy fallback when mb_push() fails (E_NOROOM / E_SHARED / E_RO):
 * - Allocates a new head segment for n bytes placed at off = cap - n so future pushes
 *   can proceed in place.
 * - Caller may pass MB_ALLOC_FALLBACK_UP / MB_ALLOC_PRIO_CRITICAL / MB_ALLOC_DMA in
 *   alloc_flags; MB_ALLOC_DMA is always inherited automatically when *pbuf is DMA-backed.
 * - Links the new head ahead of *pbuf, clears old head's MB_DF_HEAD, and updates *pbuf.
 * - Optional *out_hdr returns the writable start pointer for the caller to fill header bytes.
 */
mb_err_t mb_prepend(mb_desc_t **pbuf, uint16_t n, uint8_t alloc_flags, uint8_t **out_hdr);

/*
 * Zero-copy tail append: always allocates a new block and links it after the chain tail
 * (does NOT expand into the existing tail block's tailroom).
 * - Places data at off = 0 in the new block, clears its MB_DF_HEAD, and updates head->tot_len.
 * - Caller may pass MB_ALLOC_FALLBACK_UP / MB_ALLOC_PRIO_CRITICAL / MB_ALLOC_DMA in
 *   alloc_flags; MB_ALLOC_DMA is always inherited automatically from the current tail block.
 * - On error (NULL, non-HEAD, u16 overflow, OOM/NODESC), the original chain stays unchanged.
 * - Optional *out_tail returns the writable start pointer for the caller to fill tail bytes.
 */
mb_err_t mb_append(mb_desc_t *head, uint16_t n, uint8_t alloc_flags, uint8_t **out_tail);

#endif /* MB_CHAIN_H */
