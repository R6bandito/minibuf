#ifndef MB_ACCESS_H
#define MB_ACCESS_H

#include "mb_buf.h"
#include "mb_types.h"

/*
 * Phase 2 Step 3: Cross-segment data access helpers (spec sections 5.7, 7.7; task T07).
 *
 * Purpose:
 *   Shields upper protocol/application layers from segment boundaries while
 *   keeping hot paths zero-copy whenever data is already contiguous.
 *
 * Ownership conventions:
 *   - [borrow]  Does not transfer or consume ownership of the input buffer.
 *   - [modify]  Updates the caller-owned HEAD chain in place.
 *   - [replace] On MB_OK, replaces *pbuf with a new HEAD chain and frees the old one;
 *               on error, *pbuf remains untouched.
 */

/*
 * Zero-copy protocol header accessor (preferred for packet parsing).
 * - If logical bytes [off, off + len) lie entirely within one segment, returns a
 *   direct read-only pointer into that segment (zero bytes copied).
 * - If the range spans multiple segments, copies those len bytes into caller-supplied
 *   scratch[] and returns scratch (requires scratch != NULL).
 * - Returns NULL on invalid arguments or out-of-range access.
 * - Lifetime: returned pointer is valid only while buf is unmodified/alive (or scratch is alive).
 */
const uint8_t *mb_header_ptr(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t *scratch);

/*
 * Copy up to len bytes starting at logical offset off out of buf into dst.
 * Returns the actual number of bytes copied (0 on invalid args or off >= tot_len).
 */
uint16_t mb_copy_out(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t *dst);

/*
 * Copy len bytes from src into buf starting at logical offset off.
 * - Checks range and verifies every touched segment is exclusively writable BEFORE
 *   modifying any payload byte (all-or-nothing wrt MB_E_SHARED / MB_E_RO / MB_E_BUSY).
 */
mb_err_t mb_copy_in(mb_desc_t *buf, uint16_t off, uint16_t len, const uint8_t *src);

/*
 * Ensure the first n bytes of buf reside contiguously in the head segment.
 * - Fast path: if buf->len >= n, returns MB_OK with zero bytes copied.
 * - Slow path: allocates a contiguous block inheriting MB_BF_DMA (preserving buf->off),
 *   copies n bytes into it, adjusts remaining segments, and replaces the head segment.
 */
mb_err_t mb_pullup(mb_desc_t **pbuf, uint16_t n, uint8_t **out_data);

/*
 * Collapse an entire multi-segment chain into a single contiguous segment
 * (e.g. for legacy DMA hardware without Scatter-Gather support).
 * - Inherits MB_BF_DMA if any segment in the chain carries MB_BF_DMA.
 * - On MB_OK, consumes the old chain and updates *pbuf to the new single segment.
 */
mb_err_t mb_linearize(mb_desc_t **pbuf, uint16_t headroom);

/*
 * COPYBREAK helper: compact a small packet currently occupying an oversized block
 * into the smallest fitting pool (preserving buf->off and inheriting MB_BF_DMA).
 * - No-op returning MB_OK if buf->tot_len >= threshold or already using an optimal tier.
 */
mb_err_t mb_compact_small(mb_desc_t **pbuf, uint16_t threshold);

#endif /* MB_ACCESS_H */
