#include "mb_diag.h"

#include "mb_port.h"

#include <string.h>

/*
 * @file    mb_diag.c
 * @brief   Diagnostics, statistics snapshot, invariant audit, and leak dump (spec 4.8, 7.10; task T10).
 *
 * Purpose:
 *   Provides runtime observability and post-mortem integrity checking with zero malloc
 *   and zero printf dependency so the same code runs cleanly on bare-metal MCUs and host PCs.
 *
 * Provided API:
 *   - mb_stats()       Snapshot per-pool, descriptor, ext, reclaim, and error counters.
 *   - mb_check()       Audit invariants I1-I7 (bounds, tot_len, refcount, free-list lengths, reclaim).
 *   - mb_dump_leaks()  Report every live HEAD chain via caller-supplied callback.
 *
 * Key invariants & design notes:
 *   - mb_check() and mb_dump_leaks() execute strictly in task context (reject ISR).
 *   - Zero heap allocation: reference-count reconciliation scans live descriptors directly
 *     (O(total_descs * total_blks), acceptable for periodic/debug task-context audits on MCUs).
 *   - Read-only observers: none of these APIs mutate pool/descriptor/ext state.
 */

mb_err_t mb_stats(mb_stats_t *out) {
    const mb_core_t *core = mb_core_get();
    const mb_ext_t *ext;
    mb_crit_state_t cs;
    uint16_t pending = 0u;
    uint8_t i;

    if ((out == NULL) || !core->initialized)
        return MB_E_INVAL;

    memset(out, 0, sizeof(*out));

    /* Capture all fields inside one short critical section for a consistent snapshot */
    MB_CRIT_ENTER(cs);
    out->npools = core->npools;
    for (i = 0u; i < core->npools; i++) {
        const mb_pool_cfg_t *pc = &core->pools[i];
        const mb_pool_rt_t  *pr = &core->pool_rts[i];
        out->pools[i].blk_size  = pc->blk_size;
        out->pools[i].count     = pc->count;
        out->pools[i].free_cnt  = pr->free_cnt;
        out->pools[i].min_free  = pr->min_free;
        out->pools[i].reserve   = pr->reserve;
        out->pools[i].attr      = pc->attr;
        out->pools[i].src_id    = pc->src_id;
        out->pools[i].alloc_cnt = pr->alloc_cnt;
        out->pools[i].fail_cnt  = pr->fail_cnt;
    }

    out->desc_count    = core->desc_pool.total;
    out->desc_free_cnt = core->desc_pool.free_cnt;
    out->desc_min_free = core->desc_pool.min_free;

    out->ext_count     = core->ext_pool.count;
    out->ext_free_cnt  = core->ext_pool.free_cnt;
    out->ext_min_free  = core->ext_pool.min_free;

    ext = core->reclaim_head;
    while ((ext != NULL) && (pending <= core->ext_pool.count)) {
        pending++;
        ext = ext->link;
    }
    out->reclaim_pending_cnt = pending;
    out->svc_flags           = core->svc_flags;
    out->err_cnt             = core->err_cnt;
    out->last_err            = core->last_err;
    MB_CRIT_EXIT(cs);

    return MB_OK;
}

static mb_err_t set_report(mb_check_report_t *report, mb_err_t code, uint8_t inv, const void *obj, const char *site) {
    if (report != NULL) {
        report->code         = code;
        report->invariant_id = inv;
        report->obj          = obj;
        report->site         = site;
    }
    return code;
}

static uint16_t count_live_refs(const mb_core_t *core, const mb_blk_hdr_t *target) {
    uint16_t refs = 0u;
    uint16_t i;
    for (i = 0u; i < core->desc_pool.total; i++) {
        const mb_desc_t *d = &core->desc_pool.storage[i];
        if ((d->state != MB_STATE_FREE) && (d->blk == target))
            refs++;
    }
    return refs;
}

mb_err_t mb_check(mb_check_report_t *report) {
    const mb_core_t *core = mb_core_get();
    mb_crit_state_t cs;
    mb_err_t res = MB_OK;
    const mb_desc_t *fd;
    uint16_t cnt;
    uint16_t i;
    uint8_t p;

    (void)set_report(report, MB_OK, 0u, NULL, "ok");
    if (!core->initialized)
        return set_report(report, MB_E_INVAL, 0u, NULL, "not_initialized");
    if (MB_IN_ISR())
        return set_report(report, MB_E_CONTEXT, 0u, NULL, "in_isr");

    MB_CRIT_ENTER(cs);

    /* [I7] Descriptor pool free list length, validity, and acyclicity */
    cnt = 0u;
    fd = core->desc_pool.free_head;
    while (fd != NULL) {
        if (++cnt > core->desc_pool.total) {
            res = set_report(report, MB_E_STATE, 7u, fd, "desc_free_cycle");
            goto out;
        }
        if (!mb_desc_is_valid_ptr(&core->desc_pool, fd)) {
            res = set_report(report, MB_E_INVAL, 7u, fd, "desc_free_bad_ptr");
            goto out;
        }
        if (fd->state != MB_STATE_FREE) {
            res = set_report(report, MB_E_STATE, 7u, fd, "desc_free_not_free");
            goto out;
        }
        fd = fd->next;
    }
    if (cnt != core->desc_pool.free_cnt) {
        res = set_report(report, MB_E_STATE, 7u, &core->desc_pool, "desc_free_cnt_mismatch");
        goto out;
    }

    /* [I1 / I2 / I5] Audit every allocated descriptor */
    for (i = 0u; i < core->desc_pool.total; i++) {
        const mb_desc_t *d = &core->desc_pool.storage[i];
        uint16_t cap;

        if (d->state == MB_STATE_FREE)
            continue;
        if (d->blk == NULL) {
            res = set_report(report, MB_E_INVAL, 1u, d, "desc_null_blk");
            goto out;
        }
        if (d->blk->src_id < core->npools) {
            if (mb_pool_blk_index(&core->pools[d->blk->src_id], d->blk) == MB_FREE_END) {
                res = set_report(report, MB_E_INVAL, 1u, d, "desc_bad_pool_blk");
                goto out;
            }
        } else if (d->blk->src_id == MB_SRC_EXT) {
            if (!mb_ext_is_valid_ptr(&core->ext_pool, (const mb_ext_t *)d->blk)) {
                res = set_report(report, MB_E_INVAL, 1u, d, "desc_bad_ext_blk");
                goto out;
            }
        } else {
            res = set_report(report, MB_E_INVAL, 1u, d, "desc_bad_src_id");
            goto out;
        }

        if ((d->blk->bflags & MB_BF_FREE) != 0u) {
            res = set_report(report, MB_E_STATE, 6u, d->blk, "live_desc_free_blk");
            goto out;
        }

        cap = mb_blk_cap(d->blk);
        if (((uint32_t)d->off + (uint32_t)d->len) > (uint32_t)cap) {
            res = set_report(report, MB_E_RANGE, 1u, d, "desc_off_len_oob");
            goto out;
        }

        /* Check writable invariant inline (already inside critical section; avoid nested lock) */
        if (((d->flags & MB_DF_VIEW_RO) == 0u) &&
            ((d->blk->bflags & (MB_BF_DEV_OWNED | MB_BF_RO | MB_BF_FREE)) == 0u) &&
            (d->blk->ref_or_next == 0u)) {
            res = set_report(report, MB_E_STATE, 5u, d, "writable_ref_ne_1");
            goto out;
        }

        if ((d->flags & MB_DF_HEAD) != 0u) {
            const mb_desc_t *seg = d;
            uint32_t sum = 0u;
            uint16_t hops = 0u;
            while (seg != NULL) {
                if (++hops > core->desc_pool.total) {
                    res = set_report(report, MB_E_STATE, 2u, seg, "chain_cycle");
                    goto out;
                }
                if (!mb_desc_is_valid_ptr(&core->desc_pool, seg)) {
                    res = set_report(report, MB_E_INVAL, 2u, seg, "chain_bad_ptr");
                    goto out;
                }
                if (seg->state == MB_STATE_FREE) {
                    res = set_report(report, MB_E_STATE, 2u, seg, "chain_free_desc");
                    goto out;
                }
                if ((seg != d) && ((seg->flags & MB_DF_HEAD) != 0u)) {
                    res = set_report(report, MB_E_STATE, 2u, seg, "non_head_has_head_flag");
                    goto out;
                }
                sum += seg->len;
                seg = seg->next;
            }
            if (sum != (uint32_t)d->tot_len) {
                res = set_report(report, MB_E_STATE, 2u, d, "tot_len_mismatch");
                goto out;
            }
        }
    }

    /* [I4 / I6 / I7] Audit every built-in fixed-size block pool */
    for (p = 0u; p < core->npools; p++) {
        const mb_pool_cfg_t *pc = &core->pools[p];
        const mb_pool_rt_t  *pr = &core->pool_rts[p];
        uint16_t idx = pr->free_head;
        uint16_t free_walk = 0u;
        uint16_t active_blks = 0u;

#if (MB_DMA_CACHE_LINE > 0u)
        if ((pc->attr & MB_POOL_ATTR_DMA) != 0u) {
            uintptr_t mask = (uintptr_t)((uint32_t)MB_DMA_CACHE_LINE - 1u);
            if ((((uintptr_t)pc->base & mask) != 0u) || (((uintptr_t)pc->blk_size & mask) != 0u)) {
                res = set_report(report, MB_E_INVAL, 1u, pc, "dma_pool_unaligned");
                goto out;
            }
        }
#endif

        while (idx != MB_FREE_END) {
            if (++free_walk > pc->count) {
                res = set_report(report, MB_E_STATE, 7u, pr, "pool_free_cycle");
                goto out;
            }
            if (idx >= pc->count) {
                res = set_report(report, MB_E_INVAL, 7u, pr, "pool_free_bad_idx");
                goto out;
            }
            if ((pc->ctrl[idx].bflags & MB_BF_FREE) == 0u) {
                res = set_report(report, MB_E_STATE, 7u, &pc->ctrl[idx], "pool_free_not_marked");
                goto out;
            }
            idx = pc->ctrl[idx].ref_or_next;
        }
        if (free_walk != pr->free_cnt) {
            res = set_report(report, MB_E_STATE, 7u, pr, "pool_free_cnt_mismatch");
            goto out;
        }

        for (i = 0u; i < pc->count; i++) {
            uint16_t refs = count_live_refs(core, &pc->ctrl[i]);
            if ((pc->ctrl[i].bflags & MB_BF_FREE) != 0u) {
                if (refs != 0u) {
                    res = set_report(report, MB_E_STATE, 6u, &pc->ctrl[i], "free_blk_has_refs");
                    goto out;
                }
            } else {
                if (pc->ctrl[i].ref_or_next != refs) {
                    res = set_report(report, MB_E_STATE, 4u, &pc->ctrl[i], "blk_ref_mismatch");
                    goto out;
                }
                active_blks++;
            }
        }
        if ((uint32_t)(active_blks + pr->free_cnt) != (uint32_t)pc->count) {
            res = set_report(report, MB_E_STATE, 7u, pr, "pool_total_mismatch");
            goto out;
        }
    }

    /* [I4 / I6 / I7] Audit ext_pool and intrusive reclaim_head */
    if (core->ext_pool.count > 0u) {
        const mb_ext_t *ext = core->ext_pool.free_head;
        uint16_t ext_free_walk = 0u;
        uint16_t reclaim_walk = 0u;
        uint16_t reclaim_scan = 0u;
        uint16_t ext_active = 0u;

        while (ext != NULL) {
            if (++ext_free_walk > core->ext_pool.count) {
                res = set_report(report, MB_E_STATE, 7u, ext, "ext_free_cycle");
                goto out;
            }
            if (!mb_ext_is_valid_ptr(&core->ext_pool, ext)) {
                res = set_report(report, MB_E_INVAL, 7u, ext, "ext_free_bad_ptr");
                goto out;
            }
            if ((ext->hdr.bflags & MB_BF_FREE) == 0u) {
                res = set_report(report, MB_E_STATE, 7u, ext, "ext_free_not_marked");
                goto out;
            }
            ext = ext->link;
        }
        if (ext_free_walk != core->ext_pool.free_cnt) {
            res = set_report(report, MB_E_STATE, 7u, &core->ext_pool, "ext_free_cnt_mismatch");
            goto out;
        }

        ext = core->reclaim_head;
        while (ext != NULL) {
            if (++reclaim_walk > core->ext_pool.count) {
                res = set_report(report, MB_E_STATE, 6u, ext, "reclaim_cycle");
                goto out;
            }
            if (!mb_ext_is_valid_ptr(&core->ext_pool, ext)) {
                res = set_report(report, MB_E_INVAL, 6u, ext, "reclaim_bad_ptr");
                goto out;
            }
            if (((ext->hdr.bflags & MB_BF_RECLAIM_PENDING) == 0u) ||
                    ((ext->hdr.bflags & MB_BF_FREE) != 0u) ||
                    (ext->hdr.ref_or_next != 0u)) {
                res = set_report(report, MB_E_STATE, 6u, ext, "reclaim_bad_state");
                goto out;
            }
            ext = ext->link;
        }
        if ((core->reclaim_head != NULL) != ((core->svc_flags & MB_SVC_RECLAIM_PENDING) != 0u)) {
            res = set_report(report, MB_E_STATE, 6u, core->reclaim_head, "reclaim_flag_mismatch");
            goto out;
        }

        for (i = 0u; i < core->ext_pool.count; i++) {
            const mb_ext_t *e = &core->ext_pool.storage[i];
            uint16_t refs = count_live_refs(core, &e->hdr);
            if ((e->hdr.bflags & MB_BF_FREE) != 0u) {
                if (refs != 0u) {
                    res = set_report(report, MB_E_STATE, 6u, e, "ext_free_has_refs");
                    goto out;
                }
            } else if ((e->hdr.bflags & MB_BF_RECLAIM_PENDING) != 0u) {
                if (refs != 0u) {
                    res = set_report(report, MB_E_STATE, 6u, e, "ext_reclaim_has_refs");
                    goto out;
                }
                reclaim_scan++;
            } else {
                if (e->hdr.ref_or_next != refs) {
                    res = set_report(report, MB_E_STATE, 4u, e, "ext_ref_mismatch");
                    goto out;
                }
                ext_active++;
            }
        }
        if ((reclaim_scan != reclaim_walk) ||
                ((uint32_t)(ext_free_walk + reclaim_scan + ext_active) != (uint32_t)core->ext_pool.count)) {
            res = set_report(report, MB_E_STATE, 7u, &core->ext_pool, "ext_total_mismatch");
            goto out;
        }
    }

out:
    MB_CRIT_EXIT(cs);
    return res;
}

uint16_t mb_dump_leaks(mb_leak_cb_t cb, void *ctx) {
    const mb_core_t *core = mb_core_get();
    uint16_t found = 0u;
    uint16_t i;

    if (!core->initialized || MB_IN_ISR())
        return 0u;

    /* Snapshot one HEAD chain at a time so caller callback runs outside critical section */
    for (i = 0u; i < core->desc_pool.total; i++) {
        mb_leak_info_t info;
        mb_crit_state_t cs;
        bool is_head = false;

        memset(&info, 0, sizeof(info));
        MB_CRIT_ENTER(cs);
        {
            const mb_desc_t *d = &core->desc_pool.storage[i];
            if ((d->state != MB_STATE_FREE) && ((d->flags & MB_DF_HEAD) != 0u)) {
                const mb_desc_t *seg = d;
                uint16_t nsegs = 0u;
                while ((seg != NULL) && (nsegs < core->desc_pool.total)) {
                    if (!mb_desc_is_valid_ptr(&core->desc_pool, seg))
                        break;
                    nsegs++;
                    seg = seg->next;
                }
                info.head     = d;
                info.tot_len  = d->tot_len;
                info.nsegs    = nsegs;
                info.src_id   = (d->blk != NULL) ? d->blk->src_id : MB_SRC_INVALID;
                info.flags    = d->flags;
                info.head_ref = (d->blk != NULL) ? d->blk->ref_or_next : 0u;
                is_head       = true;
            }
        }
        MB_CRIT_EXIT(cs);

        if (is_head) {
            found++;
            if (cb != NULL)
                cb(&info, ctx);
        }
    }
    return found;
}
