#ifndef MB_SHARE_H
#define MB_SHARE_H

#include "mb_buf.h"
#include "mb_types.h"

/*
 * Phase 2 Step 2: Sharing, slicing, and Copy-On-Write (spec sections 5.6, 7.6; task T06).
 *
 * Ownership conventions:
 *   - [borrow]  Does not transfer or consume ownership of the input buffer.
 *   - [produce] Creates a new HEAD chain whose ownership belongs to the caller.
 *   - [modify]  Updates the caller-owned HEAD chain in place.
 *
 * Key rules:
 *   - Sharing is always read-only on backing blocks (ref > 1 => MB_E_SHARED on push/put).
 *   - All new blocks allocated during COW inherit MB_BF_DMA from the original backing block.
 */

/* Return the reference count of seg's backing block (0 if seg or seg->blk is NULL) */
uint16_t mb_ref_count(const mb_desc_t *seg);

/*
 * Shallow-clone an entire buffer chain (zero payload bytes copied).
 * - Allocates one new descriptor per segment via mb_seg_dup_raw() and increments blk->ref.
 * - view_flags may include MB_DF_VIEW_RO to mark the cloned view read-only without
 *   modifying the source view's flags.
 * - Transactional: rolls back all cloned descriptors on error (e.g. MB_E_NODESC).
 */
mb_err_t mb_clone(const mb_desc_t *buf, uint8_t view_flags, mb_desc_t **out);

/*
 * Create a zero-copy sub-range view covering logical bytes [off, off + len).
 * - Requires len > 0 and (off + len) <= buf->tot_len (else MB_E_RANGE / MB_E_OVERFLOW).
 * - Allocates new descriptors only for segments overlapping [off, off + len).
 * - Transactional: rolls back all created descriptors on error.
 */
mb_err_t mb_slice(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t view_flags, mb_desc_t **out);

/*
 * Copy-On-Write (COW): ensure every segment in buf is exclusively writable.
 * - Segments already writable (ref==1, non-RO, non-VIEW_RO, non-DEV_OWNED) are untouched.
 * - For each shared or read-only segment (not DEV_OWNED):
 *     * Allocates a new block preserving off/headroom and inheriting MB_BF_DMA.
 *     * Copies the segment's valid bytes (seg->len) into the new block.
 *     * Decrements the old block's refcount (reclaiming it if ref hits 0).
 *     * Clears MB_DF_VIEW_RO on that segment and swaps seg->blk to the new block.
 * - Fails with MB_E_BUSY if any segment is currently DEV_OWNED.
 */
mb_err_t mb_make_writable(mb_desc_t *buf);

#endif /* MB_SHARE_H */
