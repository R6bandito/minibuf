#ifndef MB_BUF_H
#define MB_BUF_H

#include "mb_cfg.h"
#include "mb_desc.h"
#include "mb_ext.h"
#include "mb_pool.h"
#include "mb_port.h"
#include "mb_types.h"

/* Global initialization configuration */
typedef struct mb_init_cfg {
    const mb_pool_cfg_t *pools;          /* Pool configs sorted by ascending blk_size */
    mb_pool_rt_t        *pool_rts;       /* Corresponding pool runtime state array */
    const uint16_t      *pool_reserves;  /* Per-pool reserve watermarks (NULL = all 0) */
    uint8_t              npools;         /* Number of pool tiers (1..MB_MAX_POOLS) */
    mb_desc_t           *desc_storage;   /* Static descriptor backing array */
    uint16_t             desc_count;     /* Number of descriptors */
    mb_error_hook_t      on_error;       /* Optional error hook callback (may be NULL) */
    /* Optional Phase 3 external memory & deferred reclaim configuration (NULL/0 = disabled) */
    mb_ext_t            *ext_storage;    /* Static mb_ext_t control object array */
    uint16_t             ext_count;      /* Number of external control objects */
    mb_svc_notify_t      svc_notify;     /* Optional wakeup hook for mb_service() */
} mb_init_cfg_t;

/* Global core state (spec section 4.6) */
typedef struct mb_core {
    const mb_pool_cfg_t *pools;
    mb_pool_rt_t        *pool_rts;
    uint8_t              npools;
    mb_desc_pool_t       desc_pool;
    mb_ext_pool_t        ext_pool;       /* Phase 3: external memory control objects */
    mb_ext_t            *reclaim_head;   /* Phase 3: intrusive deferred reclaim chain */
    uint32_t             svc_flags;      /* Phase 3: MB_SVC_* pending event flags */
    mb_svc_notify_t      svc_notify;     /* Phase 3: service task wakeup callback */
    mb_error_hook_t      on_error;
    uint32_t             err_cnt;
    mb_err_t             last_err;
    bool                 initialized;
} mb_core_t;

/* Initialization and read-only inspection helpers */
mb_err_t mb_init(const mb_init_cfg_t *cfg);
const mb_core_t *mb_core_get(void);
mb_core_t *mb_core_get_mut(void); /* Internal mutable accessor for mb_ext.c / mb_svc.c */
uint8_t *mb_blk_base(const mb_blk_hdr_t *blk);
uint16_t mb_blk_cap(const mb_blk_hdr_t *blk);

/* Lock-free write permission check: !(VIEW_RO) && ref==1 && !(RO | DEV_OWNED) */
bool mb_is_writable(const mb_desc_t *seg);

/* Allocate a single-segment buffer (class selection + atomic desc/block pop) */
mb_err_t mb_alloc(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out);

/* Free an entire buffer chain (always consumes; NULL is a no-op) */
void mb_free(mb_desc_t *head);

/* View query accessors */
uint8_t  *mb_data(const mb_desc_t *seg);
uint16_t  mb_len(const mb_desc_t *seg);
uint16_t  mb_tot_len(const mb_desc_t *buf);
uint16_t  mb_headroom(const mb_desc_t *seg);
uint16_t  mb_tailroom(const mb_desc_t *seg);

/* View offset operations */
mb_err_t mb_push(mb_desc_t *buf, uint16_t n, uint8_t **out_data);
mb_err_t mb_pull(mb_desc_t *buf, uint16_t n);
/*
 * Expand a HEAD buffer chain at the tail by n bytes in place (zero copy).
 * Walks to the last segment, checks its writability and tailroom, then grows
 * last->len and buf->tot_len. Earlier read-only/shared segments remain untouched.
 */
mb_err_t mb_put(mb_desc_t *buf, uint16_t n, uint8_t **out_tail);
/*
 * Shrink a single-segment HEAD to new_len (0..len), even if shared or read-only.
 * NULL, non-HEAD and multi-segment inputs return MB_E_INVAL before length checks.
 * Growing a single segment returns MB_E_RANGE. Errors leave the view unchanged.
 */
mb_err_t mb_trim(mb_desc_t *buf, uint16_t new_len);
/* Advance headroom on an empty single-segment writable HEAD buffer (len == 0). */
mb_err_t mb_reserve(mb_desc_t *buf, uint16_t n);

/* Shared internal primitive: allocate a new descriptor sharing seg->blk (ref++ under crit section) */
mb_err_t mb_seg_dup_raw(const mb_desc_t *seg, uint16_t off, uint16_t len, uint8_t flags, mb_desc_t **out);

#endif /* MB_BUF_H */
