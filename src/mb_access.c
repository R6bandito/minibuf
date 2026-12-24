#include "mb_access.h"

#include <string.h>

/*
 * @file    mb_access.c
 * @brief   Cross-segment data access helpers (spec sections 5.7, 7.7; task T07).
 *
 * Purpose:
 *   Provides safe read/write and contiguity helpers over multi-segment MiniBuf chains
 *   so protocol parsers and legacy drivers do not have to manually walk segment boundaries.
 *
 * Provided API:
 *   - mb_header_ptr()    Zero-copy pointer if contiguous, else copy into caller scratch[].
 *   - mb_copy_out()      Copy logical range [off, off + len) out to a flat buffer.
 *   - mb_copy_in()       Write flat bytes into [off, off + len) after full writability check.
 *   - mb_pullup()        Guarantee the first n bytes are contiguous in the head segment.
 *   - mb_linearize()     Merge an entire chain into a single contiguous segment.
 *   - mb_compact_small() COPYBREAK: move a small packet out of an oversized pool block.
 *
 * Key invariants & design notes:
 *   - Hot path mb_header_ptr() performs zero copies when the requested header lies in one segment.
 *   - mb_copy_in() pre-validates writability across all target segments before copying any byte.
 *   - All helpers allocating replacement blocks (pullup/linearize/compact_small) inherit
 *     MB_BF_DMA from the original backing blocks and leave *pbuf untouched on error.
 */

const uint8_t *mb_header_ptr(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t *scratch) {
    const mb_desc_t *seg;
    uint16_t skip;

    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return NULL;
    if ((len == 0u) || (((uint32_t)off + (uint32_t)len) > (uint32_t)buf->tot_len))
        return NULL;

    /* Advance to the first segment covering logical offset off */
    seg  = buf;
    skip = off;
    while ((seg != NULL) && (skip >= seg->len)) {
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }
    if (seg == NULL)
        return NULL;

    /* Fast path: requested range lies entirely inside one segment (zero copy!) */
    if ((uint32_t)(seg->len - skip) >= (uint32_t)len) {
        const uint8_t *base = mb_data(seg);
        if (base == NULL)
            return NULL;
        return base + skip;
    }

    /* Slow path: range crosses segment boundaries; reuse mb_copy_out() into scratch[] */
    if (scratch == NULL)
        return NULL;
    return (mb_copy_out(buf, off, len, scratch) == len) ? scratch : NULL;
}

uint16_t mb_copy_out(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t *dst) {
    const mb_desc_t *seg;
    uint16_t skip;
    uint16_t max_avail;
    uint16_t rem;
    uint16_t copied = 0u;

    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return 0u;
    if ((dst == NULL) || (len == 0u) || (off >= buf->tot_len))
        return 0u;

    seg  = buf;
    skip = off;
    while ((seg != NULL) && (skip >= seg->len)) {   /* Locate first segment covering off */
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }

    max_avail = (uint16_t)(buf->tot_len - off);
    rem = (len < max_avail) ? len : max_avail;      /* Clamp to remaining readable bytes */
    while ((rem > 0u) && (seg != NULL)) {
        uint16_t avail = (uint16_t)(seg->len - skip);
        uint16_t take  = (rem < avail) ? rem : avail;
        const uint8_t *p = mb_data(seg);
        if (p == NULL)
            break;
        if (take > 0u)
            memcpy(dst + copied, p + skip, take);
        copied = (uint16_t)(copied + take);
        rem    = (uint16_t)(rem - take);
        skip   = 0u;
        seg    = seg->next;
    }
    return copied;
}

/*
 * Check whether every segment touched by logical range [off, off + len) is writable.
 * Returns true if all touched segments are exclusively owned, writable, and backed
 * by valid data pointers; returns false if any touched segment fails validation.
 * Caller must validate buf (HEAD/OWNED) and off + len <= tot_len beforehand.
 */
static bool all_segs_isWritable(const mb_desc_t *buf, uint16_t off, uint16_t len) {
    const mb_desc_t *seg;
    uint16_t skip;
    uint16_t rem;

    if (len == 0u)
        return true;

    seg  = buf;
    skip = off;
    while ((seg != NULL) && (skip >= seg->len)) {   /* Locate first segment covering off */
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }

    rem = len;
    while ((rem > 0u) && (seg != NULL)) {
        uint16_t avail = (uint16_t)(seg->len - skip);
        uint16_t take  = (rem < avail) ? rem : avail;
        if (take > 0u) {
            if ((seg->blk == NULL) || ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u))
                return false;
            if (((seg->flags & MB_DF_VIEW_RO) != 0u) || ((seg->blk->bflags & MB_BF_RO) != 0u))
                return false;
            if ((seg->blk->ref_or_next != 1u) || (mb_data(seg) == NULL))
                return false;
            rem = (uint16_t)(rem - take);
        }
        skip = 0u;
        seg  = seg->next;
    }
    return (rem == 0u);
}

mb_err_t mb_copy_in(mb_desc_t *buf, uint16_t off, uint16_t len, const uint8_t *src) {
    mb_desc_t *seg;
    uint16_t skip;
    uint16_t rem;
    uint16_t copied = 0u;

    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if ((len > 0u) && (src == NULL))
        return MB_E_INVAL;
    if (((uint32_t)off + (uint32_t)len) > (uint32_t)buf->tot_len)
        return MB_E_RANGE;
    if (len == 0u)
        return MB_OK;

    /* Pre-pass: ensure every touched segment is writable before modifying any byte */
    if (!all_segs_isWritable(buf, off, len))
        return MB_E_SHARED; /* Note: bool helper collapses BUSY/RO/SHARED into MB_E_SHARED */

    seg  = buf;
    skip = off;
    while ((seg != NULL) && (skip >= seg->len)) {   /* Locate first segment covering off */
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }

    /* Write pass: guaranteed safe to copy chunk by chunk across segment boundaries */
    rem = len;
    while (rem > 0u) {
        uint16_t avail = (uint16_t)(seg->len - skip);
        uint16_t take  = (rem < avail) ? rem : avail;
        if (take > 0u) {
            memcpy(mb_data(seg) + skip, src + copied, take);
            copied = (uint16_t)(copied + take);
            rem    = (uint16_t)(rem - take);
        }
        skip = 0u;
        seg  = seg->next;
    }
    return MB_OK;
}

mb_err_t mb_pullup(mb_desc_t **pbuf, uint16_t n, uint8_t **out_data) {
    mb_desc_t *head;
    mb_desc_t *seg;
    mb_desc_t *prev = NULL;
    mb_desc_t *new_head = NULL;
    uint8_t alloc_flags = MB_ALLOC_NONE;
    uint16_t orig_tot_len;
    uint16_t rem;
    uint8_t *dst;
    mb_err_t err;

    if (out_data != NULL)
        *out_data = NULL;
    if ((pbuf == NULL) || (*pbuf == NULL))
        return MB_E_INVAL;

    head = *pbuf;
    if (((head->flags & MB_DF_HEAD) == 0u) || (head->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if (n > head->tot_len)
        return MB_E_RANGE;

    /* Fast path: first n bytes are already contiguous in the head segment */
    if (head->len >= n) {
        uint8_t *p = mb_data(head);
        if (p == NULL)
            return MB_E_INVAL;
        if (out_data != NULL)
            *out_data = p;
        return MB_OK;
    }

    /* Pass 1: inspect touched segments for DEV_OWNED and inherit MB_BF_DMA */
    rem = n;
    for (seg = head; (seg != NULL) && (rem > 0u); seg = seg->next) {
        uint16_t take = (rem < seg->len) ? rem : seg->len;
        if (take > 0u) {
            if (seg->blk == NULL)
                return MB_E_INVAL;
            if ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u)
                return MB_E_BUSY;
            if ((seg->blk->bflags & MB_BF_DMA) != 0u)
                alloc_flags |= MB_ALLOC_DMA;
            rem = (uint16_t)(rem - take);
        }
    }
    if (rem > 0u)
        return MB_E_STATE;

    /* Allocate replacement head block preserving head->off and DMA attribute */
    err = mb_alloc(n, head->off, alloc_flags, &new_head);
    if (err != MB_OK)
        return err;

    dst = mb_data(new_head);
    if ((dst == NULL) || (mb_copy_out(head, 0u, n, dst) != n)) {
        mb_free(new_head);
        return MB_E_STATE;
    }

    /* Detach completely consumed prefix segments and trim the boundary segment if any */
    orig_tot_len = head->tot_len;
    rem = n;
    seg = head;
    while ((seg != NULL) && (rem >= seg->len)) {
        rem  = (uint16_t)(rem - seg->len);
        prev = seg;
        seg  = seg->next;
    }
    if (seg != NULL) {
        seg->off = (uint16_t)(seg->off + rem);
        seg->len = (uint16_t)(seg->len - rem);
    }
    if (prev != NULL)
        prev->next = NULL;

    head->tot_len     = n;
    mb_free(head);

    new_head->next    = seg;
    new_head->tot_len = orig_tot_len;
    *pbuf = new_head;
    if (out_data != NULL)
        *out_data = dst;
    return MB_OK;
}

mb_err_t mb_linearize(mb_desc_t **pbuf, uint16_t headroom) {
    mb_desc_t *old;
    mb_desc_t *seg;
    mb_desc_t *flat = NULL;
    uint8_t alloc_flags = MB_ALLOC_NONE;
    mb_err_t err;

    if ((pbuf == NULL) || (*pbuf == NULL))
        return MB_E_INVAL;

    old = *pbuf;
    if (((old->flags & MB_DF_HEAD) == 0u) || (old->state != MB_STATE_OWNED))
        return MB_E_INVAL;

    /* Fast path: already a single writable segment with sufficient headroom */
    if ((old->next == NULL) && mb_is_writable(old) && (old->off >= headroom))
        return MB_OK;

    /* Scan entire chain: reject DEV_OWNED and inherit MB_BF_DMA if any segment has it */
    for (seg = old; seg != NULL; seg = seg->next) {
        if (seg->blk == NULL)
            return MB_E_INVAL;
        if ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u)
            return MB_E_BUSY;
        if ((seg->blk->bflags & MB_BF_DMA) != 0u)
            alloc_flags |= MB_ALLOC_DMA;
    }

    /* Allocate one contiguous block capable of holding headroom + tot_len */
    err = mb_alloc(old->tot_len, headroom, alloc_flags, &flat);
    if (err != MB_OK)
        return err;

    if (old->tot_len > 0u) {
        uint8_t *dst = mb_data(flat);
        if ((dst == NULL) || (mb_copy_out(old, 0u, old->tot_len, dst) != old->tot_len)) {
            mb_free(flat);
            return MB_E_STATE;
        }
    }

    *pbuf = flat;
    mb_free(old);
    return MB_OK;
}

mb_err_t mb_compact_small(mb_desc_t **pbuf, uint16_t threshold) {
    const mb_core_t *core = mb_core_get();
    mb_desc_t *old;
    mb_desc_t *seg;
    mb_desc_t *compact = NULL;
    uint8_t alloc_flags = MB_ALLOC_NONE;
    uint32_t old_total_cap = 0u;
    uint32_t need;
    bool has_smaller = false;
    uint8_t i;
    mb_err_t err;

    if ((pbuf == NULL) || (*pbuf == NULL))
        return MB_E_INVAL;

    old = *pbuf;
    if (((old->flags & MB_DF_HEAD) == 0u) || (old->state != MB_STATE_OWNED))
        return MB_E_INVAL;

    /* Optimization hint: packets at or above threshold are left untouched */
    if (old->tot_len >= threshold)
        return MB_OK;
    if (!core->initialized)
        return MB_E_INVAL;

    /* Scan chain: reject DEV_OWNED, inherit MB_BF_DMA, and sum occupied block capacity */
    for (seg = old; seg != NULL; seg = seg->next) {
        if (seg->blk == NULL)
            return MB_E_INVAL;
        if ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u)
            return MB_E_BUSY;
        if ((seg->blk->bflags & MB_BF_DMA) != 0u)
            alloc_flags |= MB_ALLOC_DMA;
        old_total_cap += (uint32_t)mb_blk_cap(seg->blk);
    }

    /* Fast path: skip mb_alloc() if no strictly smaller fitting pool tier exists */
    need = (uint32_t)old->tot_len + (uint32_t)old->off;
    for (i = 0u; i < core->npools; i++) {
        const mb_pool_cfg_t *pc = &core->pools[i];
        if (((alloc_flags & MB_ALLOC_DMA) != 0u) && ((pc->attr & MB_POOL_ATTR_DMA) == 0u))
            continue;
        if ((uint32_t)pc->blk_size < old_total_cap) {
            if ((uint32_t)pc->blk_size >= need) {
                has_smaller = true;
                break;
            }
        } else {
            break;  /* Pools are sorted ascending by blk_size */
        }
    }
    if (!has_smaller)
        return MB_OK;

    /* Best-effort allocation; if smaller tier is empty, keep old packet intact */
    err = mb_alloc(old->tot_len, old->off, alloc_flags, &compact);
    if (err != MB_OK)
        return MB_OK;
    if ((uint32_t)mb_blk_cap(compact->blk) >= old_total_cap) {
        mb_free(compact);
        return MB_OK;
    }

    if (old->tot_len > 0u) {
        uint8_t *dst = mb_data(compact);
        if ((dst == NULL) || (mb_copy_out(old, 0u, old->tot_len, dst) != old->tot_len)) {
            mb_free(compact);
            return MB_E_STATE;
        }
    }

    *pbuf = compact;
    mb_free(old);
    return MB_OK;
}
