#include "mb_chain.h"

/*
 * @file    mb_chain.c
 * @brief   Multi-segment chain operations engine (spec sections 3.7, 5.4, 5.5, 7.5; task T05).
 *
 * Purpose:
 *   Extends single-segment buffers into arbitrary multi-segment chains (up to 65535 B)
 *   for payloads exceeding a single pool block size, without copying payload bytes.
 *
 * Provided API:
 *   - mb_seg_first()    Return chain head pointer (borrowed cursor; do not free non-HEAD).
 *   - mb_seg_next()     Return next segment pointer along the singly linked chain.
 *   - mb_seg_count()    Count total segments in a chain.
 *   - mb_alloc_chain()  Allocate a single block if it fits, else chain multiple blocks.
 *   - mb_cat()          Zero-copy append tail onto head (consumes tail on MB_OK only).
 *   - mb_split()        Split head at offset at into two independent HEAD chains.
 *   - mb_prepend()      Zero-copy fallback for failed mb_push() by linking a new head block.
 *   - mb_append()       Always allocate a new block and link it after the chain tail.
 *
 * Key invariants & design notes:
 *   - Only the HEAD segment sets MB_DF_HEAD and maintains tot_len; continuation segments
 *     keep MB_DF_HEAD cleared and tot_len = 0.
 *   - Transactional mb_alloc_chain(): rolls back all acquired segments on any failure
 *     (never returns a partial chain); enables FALLBACK_UP internally for tail remainders.
 *   - Consuming APIs (mb_cat) transfer tail ownership only on MB_OK; on error (e.g.
 *     self-cat, non-HEAD, overflow), both chains remain untouched.
 *   - mb_split() rejects at == 0 or at >= tot_len to preserve single ownership;
 *     boundary splits unlink with zero sharing, while mid-block splits call mb_seg_dup_raw()
 *     to share the backing block with ref++ under a short critical section.
 *   - mb_prepend() inherits MB_BF_DMA from the existing head block (avoids non-DMA headers
 *     breaking TX DMA) and places data at off = cap - n to leave room for future pushes.
 */

/* --- Chain traversal helpers --- */

/* Return the first segment of a chain (NULL if buf is NULL) */
mb_desc_t *mb_seg_first(const mb_desc_t *buf) {
    return (mb_desc_t *)buf;
}

/* Return the next segment after seg (NULL if seg is NULL or tail) */
mb_desc_t *mb_seg_next(const mb_desc_t *seg) {
    return (seg != NULL) ? seg->next : NULL;
}

/* Count total segments in the chain (0 if buf is NULL) */
uint16_t mb_seg_count(const mb_desc_t *buf) {
    uint16_t cnt = 0u;
    const mb_desc_t *seg = buf;
    while (seg != NULL) {
        cnt++;
        seg = seg->next;
    }
    return cnt;
}

/* --- Transactional multi-segment allocation --- */

/* Find the largest currently available block size matching alloc_flags (DMA / reserve) */
static uint16_t find_max_avail_blk_size(const mb_core_t *core, uint8_t alloc_flags) {
    mb_crit_state_t cs;
    uint16_t best = 0u;
    uint8_t i;
    bool critical = ((alloc_flags & MB_ALLOC_PRIO_CRITICAL) != 0u);

    /* Snapshot only the tiers. mb_alloc() rechecks availability under its
     * own critical section, so do not hold this one across allocation. */
    MB_CRIT_ENTER(cs);
    for (i = 0u; i < core->npools; i++) {
        const mb_pool_cfg_t *pc = &core->pools[i];
        const mb_pool_rt_t  *rt = &core->pool_rts[i];
        if (((alloc_flags & MB_ALLOC_DMA) != 0u) && ((pc->attr & MB_POOL_ATTR_DMA) == 0u))
            continue;
        if (rt->free_cnt == 0u)
            continue;
        if (!critical && (rt->free_cnt <= rt->reserve))
            continue;
        if (pc->blk_size > best)
            best = pc->blk_size;
    }
    MB_CRIT_EXIT(cs);
    return best;
}

mb_err_t mb_alloc_chain(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out) {
    const mb_core_t *core = mb_core_get();
    uint32_t tot_length;
    uint8_t seg_flags;
    mb_desc_t *head = NULL;
    mb_desc_t *tail = NULL;
    bool first = true;
    uint32_t remaining = size;

    if (out != NULL)
        *out = NULL;
    if (!core->initialized || (out == NULL))
        return MB_E_INVAL;
    tot_length = (uint32_t)size + (uint32_t)headroom;
    if (tot_length > 0xFFFFu)
        return MB_E_OVERFLOW;

    seg_flags = (uint8_t)(alloc_flags | MB_ALLOC_ALLOW_CHAIN | MB_ALLOC_FALLBACK_UP);
    if (mb_alloc(size, headroom, alloc_flags, out) == MB_OK)    /* Fast path: fits in one block */
        return MB_OK;
    if (size == 0u)
        return MB_E_NOMEM;  /* Headroom alone does not fit in any single block */

    while (remaining > 0u) {
        uint16_t hr = first ? headroom : 0u;
        uint16_t chunk_cap = find_max_avail_blk_size(core, alloc_flags);
        uint16_t usable;
        uint16_t take;
        mb_desc_t *seg = NULL;
        mb_err_t err;

        if (chunk_cap <= hr) {  /* Pool exhausted or head block cannot fit headroom; roll back */
            mb_free(head);
            return MB_E_NOMEM;
        }
        usable = (uint16_t)(chunk_cap - hr);
        take = (remaining < (uint32_t)usable) ? (uint16_t)remaining : usable;

        err = mb_alloc(take, hr, seg_flags, &seg);
        if (err != MB_OK) {     /* Roll back entire partial chain on any error */
            mb_free(head);
            return err;
        }

        if (first) {
            head = tail = seg;
            first = false;
        } else {
            seg->flags &= (uint8_t)~MB_DF_HEAD;
            seg->tot_len = 0u;
            tail->next = seg;
            tail = seg;
        }
        remaining -= (uint32_t)take;
    }

    head->tot_len = size;
    *out = head;
    return MB_OK;
}

/* --- Zero-copy concatenation, splitting, and prepending --- */

mb_err_t mb_cat(mb_desc_t *head, mb_desc_t *tail) {
    if (head == NULL || tail == NULL)
        return MB_E_INVAL;
    if ((head->flags & MB_DF_HEAD) == 0u || (head->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if ((tail->flags & MB_DF_HEAD) == 0u || (tail->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if (head == tail)       /* Prevent self-concatenation cycle */
        return MB_E_INVAL;

    if ((uint32_t)head->tot_len + (uint32_t)tail->tot_len > 0xFFFFu)    /* Guard against u16 overflow */
        return MB_E_OVERFLOW;
    mb_desc_t *last = head;
    while (last->next != NULL) {
        last = last->next;
        if (last == tail)   /* Defensive cycle check */
            return MB_E_INVAL;
    }

    tail->flags &= (uint8_t)~MB_DF_HEAD;
    last->next = tail;
    head->tot_len = (uint16_t)(head->tot_len + tail->tot_len);
    tail->tot_len = 0u;

    return MB_OK;
}

mb_err_t mb_split(mb_desc_t *head, uint16_t at, mb_desc_t **tail_out) {
    mb_desc_t *seg;
    mb_desc_t *prev = NULL;
    mb_desc_t *tail = NULL;
    uint16_t rem;

    if (tail_out != NULL)
        *tail_out = NULL;
    if ((head == NULL) || (tail_out == NULL))
        return MB_E_INVAL;
    if (((head->flags & MB_DF_HEAD) == 0u) || (head->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if ((at == 0u) || (at >= head->tot_len))    /* Returning head on at=0 would violate single ownership */
        return MB_E_RANGE;

    seg = head;
    rem = at;
    while ((seg->next != NULL) && (rem >= seg->len)) {  /* Subtract current seg->len before advancing */
        rem  = (uint16_t)(rem - seg->len);
        prev = seg;
        seg  = seg->next;
    }
    if (rem >= seg->len)    /* Defensive guard against corrupted tot_len */
        return MB_E_STATE;

    if (rem == 0u) {        /* Case A: split falls on a segment boundary (zero copy, zero sharing) */
        if (prev == NULL)
            return MB_E_STATE;
        prev->next    = NULL;
        tail          = seg;
        tail->flags  |= MB_DF_HEAD;
        tail->tot_len = (uint16_t)(head->tot_len - at);
        head->tot_len = at;
        *tail_out     = tail;
        return MB_OK;
    }

    /* Case B: split falls mid-block; share seg->blk via mb_seg_dup_raw() (ref++ under crit section) */
    {
        uint8_t tail_flags = (uint8_t)((seg->flags & (uint8_t)~MB_DF_DEV) | MB_DF_HEAD);
        mb_err_t err = mb_seg_dup_raw(seg,
                                      (uint16_t)(seg->off + rem),
                                      (uint16_t)(seg->len - rem),
                                      tail_flags,
                                      &tail);
        if (err != MB_OK)
            return err;

        tail->next    = seg->next;
        tail->tot_len = (uint16_t)(head->tot_len - at);
        seg->len      = rem;
        seg->next     = NULL;
        head->tot_len = at;
        *tail_out     = tail;
    }
    return MB_OK;
}

/* Zero-copy fallback for failed mb_push(): prepend a new head block placed at off = cap - n */
mb_err_t mb_prepend(mb_desc_t **pbuf, uint16_t n, uint8_t alloc_flags, uint8_t **out_hdr) {
    mb_desc_t *old;
    mb_desc_t *h = NULL;
    mb_err_t err;
    uint16_t cap;
    uint8_t flags = (uint8_t)(alloc_flags & (MB_ALLOC_DMA | MB_ALLOC_PRIO_CRITICAL | MB_ALLOC_FALLBACK_UP));

    if (out_hdr != NULL)
        *out_hdr = NULL;
    if ((pbuf == NULL) || (*pbuf == NULL))
        return MB_E_INVAL;
    old = *pbuf;
    if (((old->flags & MB_DF_HEAD) == 0u) || (old->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if (((uint32_t)old->tot_len + (uint32_t)n) > 0xFFFFu)
        return MB_E_OVERFLOW;
    if (n == 0u)
        return MB_OK;

    if ((old->blk != NULL) && ((old->blk->bflags & MB_BF_DMA) != 0u))
        flags |= MB_ALLOC_DMA;                  /* Inherit DMA capability from the existing head block */
    err = mb_alloc(n, 0u, flags, &h);           /* Original chain stays untouched on failure */
    if (err != MB_OK)
        return err;

    cap = mb_blk_cap(h->blk);
    h->off = (uint16_t)(cap - n);               /* Place near block end to leave headroom for future pushes */

    old->flags  &= (uint8_t)~MB_DF_HEAD;
    h->tot_len   = (uint16_t)(old->tot_len + n);
    old->tot_len = 0u;
    h->next      = old;
    *pbuf        = h;

    if (out_hdr != NULL)
        *out_hdr = mb_data(h);
    return MB_OK;
}

/* Always allocate a new block (off = 0) and link it after the chain tail */
mb_err_t mb_append(mb_desc_t *head, uint16_t n, uint8_t alloc_flags, uint8_t **out_tail) {
    mb_desc_t *last;
    mb_desc_t *t = NULL;
    mb_err_t err;
    uint8_t flags = (uint8_t)(alloc_flags & (MB_ALLOC_DMA | MB_ALLOC_PRIO_CRITICAL | MB_ALLOC_FALLBACK_UP));

    if (out_tail != NULL)
        *out_tail = NULL;
    if ((head == NULL) || ((head->flags & MB_DF_HEAD) == 0u) || (head->state != MB_STATE_OWNED))
        return MB_E_INVAL;
    if (((uint32_t)head->tot_len + (uint32_t)n) > 0xFFFFu)
        return MB_E_OVERFLOW;
    if (n == 0u)
        return MB_OK;

    last = head;
    while (last->next != NULL)
        last = last->next;

    if ((last->blk != NULL) && ((last->blk->bflags & MB_BF_DMA) != 0u))
        flags |= MB_ALLOC_DMA;                  /* Inherit DMA capability from the current tail block */
    err = mb_alloc(n, 0u, flags, &t);           /* Original chain stays untouched on failure */
    if (err != MB_OK)
        return err;

    t->flags     &= (uint8_t)~MB_DF_HEAD;
    t->tot_len    = 0u;
    last->next    = t;
    head->tot_len = (uint16_t)(head->tot_len + n);

    if (out_tail != NULL)
        *out_tail = mb_data(t);
    return MB_OK;
}
