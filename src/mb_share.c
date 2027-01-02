#include "mb_share.h"

#include "mb_port.h"

#include <string.h>

/*
 * @file    mb_share.c
 * @brief   Sharing, slicing, and Copy-On-Write engine (spec sections 5.6, 7.6; task T06).
 *
 * Purpose:
 *   Enables zero-copy fan-out (e.g. TX + retransmission queue), sub-range packet
 *   slicing, and safe on-demand Copy-On-Write (COW) without locking payload data.
 *
 * Provided API:
 *   - mb_ref_count()     Inspect the backing block's current reference count.
 *   - mb_clone()         Shallow-clone an entire chain (zero payload copy, ref++ per seg).
 *   - mb_slice()         Create a zero-copy view covering logical range [off, off + len).
 *   - mb_make_writable() Replace shared or read-only segments with private writable copies.
 *
 * Key invariants & design notes:
 *   - Reuses mb_seg_dup_raw() so descriptor allocation, ref overflow checks, and
 *     DEV_OWNED rejection live in one audited place.
 *   - mb_clone() and mb_slice() are transactional: roll back via mb_free() on any error.
 *   - mb_make_writable() leaves already-writable segments untouched (zero wasted copies),
 *     preserves each segment's headroom (seg->off), and inherits MB_BF_DMA so DMA TX
 *     paths never receive non-DMA replacement blocks.
 *   - Only view-local MB_DF_VIEW_RO flags are accepted in view_flags.
 */

uint16_t mb_ref_count(const mb_desc_t *seg) {
    mb_crit_state_t cs;
    uint8_t bflags;
    uint16_t ref;

    if (seg == NULL || seg->blk == NULL)
        return 0u;

    MB_CRIT_ENTER(cs);
    bflags = seg->blk->bflags;
    ref    = seg->blk->ref_or_next;
    MB_CRIT_EXIT(cs);

    if ((bflags & MB_BF_FREE) != 0u)
        return 0u;
    return ref;
}

mb_err_t mb_clone(const mb_desc_t *buf, uint8_t view_flags, mb_desc_t **out) {
    if (out != NULL)
        *out = NULL;
    if (buf == NULL || out == NULL)
        return MB_E_INVAL;
    if ((buf->flags & MB_DF_HEAD) == 0u || (buf->state != MB_STATE_OWNED))    /* Must clone from a valid owned HEAD segment */
        return MB_E_INVAL;
    uint8_t ro_flag = 0;
    const mb_desc_t *seg = buf;
    mb_desc_t *dup = NULL;
    mb_desc_t *head = NULL;
    mb_desc_t *tail = NULL;
    uint8_t is_first = 1;
    ro_flag = (uint8_t)(view_flags & MB_DF_VIEW_RO);

    while (seg != NULL) {
        uint8_t seg_flag = (uint8_t)((seg->flags & MB_DF_VIEW_RO) | ro_flag);
        if (is_first) 
            seg_flag |= MB_DF_HEAD;
        mb_err_t err = mb_seg_dup_raw(seg, seg->off, seg->len, seg_flag, &dup);
        if (err != MB_OK) {
            mb_free(head);
            return err;
        }
        if (is_first) {
            is_first = 0u;
            head = dup;
            tail = dup;
        } else {
            tail->next = dup;
            tail = dup;
        }
        seg = seg->next;
    }
    head->tot_len = buf->tot_len;
    *out = head;
    return MB_OK;
}

mb_err_t mb_slice(const mb_desc_t *buf, uint16_t off, uint16_t len, uint8_t view_flags, mb_desc_t **out) {
    const mb_desc_t *seg;
    mb_desc_t *head = NULL;
    mb_desc_t *tail = NULL;
    uint16_t skip;
    uint16_t rem;
    uint8_t ro_flag;

    if (out != NULL)
        *out = NULL;
    if ((buf == NULL) || (out == NULL))
        return MB_E_INVAL;
    if (((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if ((len == 0u) || (((uint32_t)off + (uint32_t)len) > (uint32_t)buf->tot_len))
        return MB_E_RANGE;

    ro_flag = (uint8_t)(view_flags & MB_DF_VIEW_RO);
    seg     = buf;
    skip    = off;
    while ((seg != NULL) && (skip >= seg->len)) {   /* Advance to the first overlapping segment */
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }

    rem = len;
    while ((rem > 0u) && (seg != NULL)) {
        uint16_t avail = (uint16_t)(seg->len - skip);
        uint16_t take  = (rem < avail) ? rem : avail;
        uint8_t seg_flags = (uint8_t)((seg->flags & MB_DF_VIEW_RO) | ro_flag);
        mb_desc_t *dup = NULL;
        mb_err_t err;

        if (head == NULL)
            seg_flags |= MB_DF_HEAD;
        err = mb_seg_dup_raw(seg, (uint16_t)(seg->off + skip), take, seg_flags, &dup);
        if (err != MB_OK) {     /* Transactional rollback on error */
            mb_free(head);
            return err;
        }
        if (head == NULL)
            head = tail = dup;
        else {
            tail->next = dup;
            tail = dup;
        }
        skip = 0u;
        rem  = (uint16_t)(rem - take);
        seg  = seg->next;
    }
    if (rem != 0u) {    /* Defensive guard against corrupted tot_len */
        mb_free(head);
        return MB_E_STATE;
    }

    head->tot_len = len;
    *out = head;
    return MB_OK;
}

mb_err_t mb_make_writable(mb_desc_t *buf) {
    mb_desc_t *seg, *tmp;
    mb_desc_t *pending = NULL;
    mb_desc_t **link = &pending;
    uint16_t skip = 0u, pending_len = 0u;
    mb_err_t err = MB_OK;

    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u) || (buf->state != MB_STATE_OWNED))
        return MB_E_INVAL;

    /* Prepare private copies without touching the input or dropping any refs. */
    for (seg = buf; seg != NULL; seg = seg->next) {
        uint8_t alloc_flags = MB_ALLOC_NONE;
        if (mb_is_writable(seg)) {
            skip++;
            continue;
        }
        if (seg->blk == NULL) {
            err = MB_E_INVAL;
            break;
        }
        if ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u) {
            err = MB_E_BUSY;
            break;
        }
        if ((seg->blk->bflags & MB_BF_DMA) != 0u)
            alloc_flags |= MB_ALLOC_DMA;

        err = mb_alloc(seg->len, seg->off, alloc_flags, &tmp);
        if (err != MB_OK)
            break;
        if (seg->len > 0u)
            memcpy(mb_data(tmp), mb_data(seg), seg->len);

        /* Private non-HEADs have no total length. Record how many unchanged
         * descriptors precede this target since the last copy (or chain start).
         * The descriptor pool count bounds each gap to uint16_t. */
        tmp->flags &= (uint8_t)~MB_DF_HEAD;
        tmp->tot_len = skip;
        skip = 0u;
        pending_len = (uint16_t)(pending_len + tmp->len);
        *link = tmp;
        link = &tmp->next;
    }

    if (pending == NULL)
        return err;

    if (err == MB_OK) {
        /* Commit without allocation, callbacks or rechecking shared refs. */
        seg = buf;
        for (tmp = pending; tmp != NULL; tmp = tmp->next) {
            mb_blk_hdr_t *old_blk;
            for (skip = 0u; skip < tmp->tot_len; skip++)
                seg = seg->next;
            old_blk = seg->blk;
            seg->blk = tmp->blk;
            seg->flags &= (uint8_t)~MB_DF_VIEW_RO;
            tmp->blk = old_blk;
            seg = seg->next;
        }
    }

    /* Free the new copies on failure, or the old refs after ALL swaps.
     * External release callbacks can now observe only the committed chain. */
    pending->tot_len = pending_len;
    pending->flags |= MB_DF_HEAD;
    mb_free(pending);
    return err;
}
