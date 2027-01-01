#ifndef MB_EASY_H
#define MB_EASY_H

#include "mb_buf.h"
#include "mb_pools_def.h"

/*
 * Optional one-line startup wrapper backed by the X-Macro table in mb_pools_def.h.
 *
 * Note:
 *   Compile src/mb_easy.c ONLY when you want a default static MiniBuf instance.
 *   Advanced multi-instance / custom-section projects may still call mb_init(&cfg) directly.
 */

/* Auto-generated pool IDs matching MB_POOL_LIST(X) order (guaranteed src_id == index) */
enum {
#define MB_X_ENUM(name, blk_size, count, reserve, attr, mem_attr) MB_POOL_ID_##name,
    MB_POOL_LIST(MB_X_ENUM)
#undef MB_X_ENUM
    MB_CFG_NPOOLS
};

/*
 * Initialize the default static MiniBuf instance generated from MB_POOL_LIST(X).
 * Pass NULL for on_error / svc_notify when not needed (or use MB_INIT_DEFAULT()).
 */
mb_err_t mb_init_default(mb_error_hook_t on_error, mb_svc_notify_t svc_notify);

#define MB_INIT_DEFAULT() mb_init_default(NULL, NULL)

#endif /* MB_EASY_H */
