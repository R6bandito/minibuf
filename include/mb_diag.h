#ifndef MB_DIAG_H
#define MB_DIAG_H

#include "mb_buf.h"
#include "mb_cfg.h"
#include "mb_types.h"

/*
 * Phase 3 Step 3: Diagnostics, statistics, and invariant auditing (spec sections 4.8, 7.10; task T10).
 *
 * Design notes:
 *   - Strictly zero malloc and zero printf dependency inside the library.
 *   - mb_dump_leaks() delivers findings via caller callback (UART / RTT / test counter).
 *   - mb_check() runs only in task context (rejects ISR with MB_E_CONTEXT) and audits
 *     invariants I1-I7 with zero heap allocation.
 */

/* Per-pool runtime statistics snapshot */
typedef struct mb_pool_stats {
    uint16_t blk_size;
    uint16_t count;
    uint16_t free_cnt;
    uint16_t min_free;
    uint16_t reserve;
    uint8_t  attr;
    uint8_t  src_id;
    uint32_t alloc_cnt;
    uint32_t fail_cnt;
} mb_pool_stats_t;

/* System-wide MiniBuf statistics snapshot */
typedef struct mb_stats {
    uint8_t         npools;
    mb_pool_stats_t pools[MB_MAX_POOLS];
    uint16_t        desc_count;
    uint16_t        desc_free_cnt;
    uint16_t        desc_min_free;
    uint16_t        ext_count;
    uint16_t        ext_free_cnt;
    uint16_t        ext_min_free;
    uint16_t        reclaim_pending_cnt;
    uint32_t        svc_flags;
    uint32_t        err_cnt;
    mb_err_t        last_err;
} mb_stats_t;

/* Failure report populated by mb_check() on the first violated invariant */
typedef struct mb_check_report {
    mb_err_t    code;          /* MB_OK if healthy, else error code */
    uint8_t     invariant_id;  /* 1..7 corresponding to spec section 4.8 (0 = OK) */
    const void *obj;           /* Offending descriptor / block header / ext pointer */
    const char *site;          /* Short static ASCII reason tag */
} mb_check_report_t;

/* Information reported for each live (potentially leaked) HEAD chain */
typedef struct mb_leak_info {
    const mb_desc_t *head;     /* Live HEAD descriptor pointer */
    uint16_t         tot_len;  /* Logical chain byte length */
    uint16_t         nsegs;    /* Number of segments in chain */
    uint8_t          src_id;   /* Head block src_id (pool index or MB_SRC_EXT) */
    uint8_t          flags;    /* Head descriptor flags */
    uint16_t         head_ref; /* Head block reference count */
} mb_leak_info_t;

typedef void (*mb_leak_cb_t)(const mb_leak_info_t *info, void *ctx);

/*
 * Capture a consistent snapshot of all pool, descriptor, ext, and error statistics.
 * Returns MB_E_INVAL if out == NULL or MiniBuf is not initialized.
 */
mb_err_t mb_stats(mb_stats_t *out);

/*
 * Audit MiniBuf invariants I1-I7 across all pools, descriptors, ext objects, and reclaim_head.
 * - Task context only; returns MB_E_CONTEXT if called from ISR.
 * - Returns MB_OK if all invariants hold, else fills *report (if non-NULL) and returns error.
 */
mb_err_t mb_check(mb_check_report_t *report);

/*
 * Enumerate every live HEAD descriptor via callback (useful after shutdown/drain to catch leaks).
 * - Returns the number of live HEAD chains reported (0 if none or invalid args).
 * - Task context only; returns 0 if called from ISR.
 */
uint16_t mb_dump_leaks(mb_leak_cb_t cb, void *ctx);

#endif /* MB_DIAG_H */
