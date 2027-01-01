#include "mb_easy.h"

/*
 * @file    mb_easy.c
 * @brief   X-Macro-generated default static MiniBuf instance (opt-in convenience layer).
 *
 * Purpose:
 *   Eliminates 30-40 lines of manual static array boilerplate for the common single-instance
 *   case. All pool backing buffers, out-of-band ctrl[] tables, runtime structs, reserve
 *   watermarks, descriptor pool, and optional ext pool are expanded directly from
 *   MB_POOL_LIST(X) in include/mb_pools_def.h.
 *
 * Key design notes:
 *   - Zero runtime arena splitting overhead; all arrays are statically allocated at link time.
 *   - src_id is auto-bound to MB_POOL_ID_<name>, preventing src_id != index bugs.
 *   - Opt-in compilation unit: projects using custom mb_init(&cfg) do not need to link this file.
 */

/* 1. Expand static Payload backing buffers and out-of-band 4B ctrl[] tables */
#define MB_X_STORAGE(name, blk_size, count, reserve, attr, mem_attr)            \
    static mem_attr         uint8_t      s_mem_##name[(size_t)(count) * (size_t)(blk_size)]; \
    static MB_MEM_ATTR_CTRL mb_blk_hdr_t s_ctrl_##name[(count)];
MB_POOL_LIST(MB_X_STORAGE)
#undef MB_X_STORAGE

/* 2. Expand per-pool runtime dashboards and reserve watermarks */
static mb_pool_rt_t s_rts[MB_CFG_NPOOLS];

static const uint16_t s_reserves[MB_CFG_NPOOLS] = {
#define MB_X_RESV(name, blk_size, count, reserve, attr, mem_attr) (uint16_t)(reserve),
    MB_POOL_LIST(MB_X_RESV)
#undef MB_X_RESV
};

/* 3. Expand Flash-friendly read-only pool configuration table */
static const mb_pool_cfg_t s_pools[MB_CFG_NPOOLS] = {
#define MB_X_CFG(name, blk_size, count, reserve, attr, mem_attr) \
    { s_mem_##name, s_ctrl_##name, (uint16_t)(blk_size), (uint16_t)(count), (uint8_t)(attr), (uint8_t)MB_POOL_ID_##name },
    MB_POOL_LIST(MB_X_CFG)
#undef MB_X_CFG
};

/* 4. Expand descriptor pool and optional external control object pool */
static MB_MEM_ATTR_CTRL mb_desc_t s_descs[MB_CFG_DESC_COUNT];

#if (MB_CFG_EXT_COUNT > 0u)
static MB_MEM_ATTR_CTRL mb_ext_t s_exts[MB_CFG_EXT_COUNT];
#endif

mb_err_t mb_init_default(mb_error_hook_t on_error, mb_svc_notify_t svc_notify) {
    mb_init_cfg_t cfg;

    cfg.pools         = s_pools;
    cfg.pool_rts      = s_rts;
    cfg.pool_reserves = s_reserves;
    cfg.npools        = (uint8_t)MB_CFG_NPOOLS;
    cfg.desc_storage  = s_descs;
    cfg.desc_count    = (uint16_t)MB_CFG_DESC_COUNT;
    cfg.on_error      = on_error;
    cfg.svc_notify    = svc_notify;
#if (MB_CFG_EXT_COUNT > 0u)
    cfg.ext_storage   = s_exts;
    cfg.ext_count     = (uint16_t)MB_CFG_EXT_COUNT;
#else
    cfg.ext_storage   = NULL;
    cfg.ext_count     = 0u;
#endif
    return mb_init(&cfg);
}
