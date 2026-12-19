#ifndef MB_BUF_H
#define MB_BUF_H

#include "mb_cfg.h"
#include "mb_desc.h"
#include "mb_pool.h"
#include "mb_port.h"
#include "mb_types.h"

/* 初始化配置结构体 */
typedef struct mb_init_cfg {
    const mb_pool_cfg_t *pools;          /* 按 blk_size 升序排列的池配置数组 */
    mb_pool_rt_t        *pool_rts;       /* 对应的池运行时状态数组 */
    const uint16_t      *pool_reserves;  /* 各池保留水位（可为 NULL，默认全 0） */
    uint8_t              npools;         /* 池数量（1..MB_MAX_POOLS） */
    mb_desc_t           *desc_storage;   /* 描述符静态数组 */
    uint16_t             desc_count;     /* 描述符数量 */
    mb_error_hook_t      on_error;       /* 错误钩子（可为 NULL） */
} mb_init_cfg_t;

/* 全局核心状态（里程碑 1 精简版，对应架构文档 4.6 节） */
typedef struct mb_core {
    const mb_pool_cfg_t *pools;
    mb_pool_rt_t        *pool_rts;
    uint8_t              npools;
    mb_desc_pool_t       desc_pool;
    mb_error_hook_t      on_error;
    uint32_t             err_cnt;
    mb_err_t             last_err;
    bool                 initialized;
} mb_core_t;

/* --- 框架已提供的辅助与初始化接口 --- */
mb_err_t mb_init(const mb_init_cfg_t *cfg);
const mb_core_t *mb_core_get(void);
uint8_t *mb_blk_base(const mb_blk_hdr_t *blk);
uint16_t mb_blk_cap(const mb_blk_hdr_t *blk);

/* --- 第 3 步练习：请在 src/mb_buf.c 中实现以下接口 --- */

/* 写权限判定（无锁）：!(VIEW_RO) && ref==1 && !(RO | DEV_OWNED) */
bool mb_is_writable(const mb_desc_t *seg);

/* 申请单段缓冲区：规格选择 + 临界区内弹出描述符和块 */
mb_err_t mb_alloc(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out);

/* 释放整条缓冲区链（永远消费；NULL 为空操作） */
void mb_free(mb_desc_t *head);

/* 视图查询接口 */
uint8_t  *mb_data(const mb_desc_t *seg);
uint16_t  mb_len(const mb_desc_t *seg);
uint16_t  mb_tot_len(const mb_desc_t *buf);
uint16_t  mb_headroom(const mb_desc_t *seg);
uint16_t  mb_tailroom(const mb_desc_t *seg);

/* 视图偏移操作（里程碑 1 按单段语义实现，tot_len 同步更新） */
mb_err_t mb_push(mb_desc_t *buf, uint16_t n, uint8_t **out_data);
mb_err_t mb_pull(mb_desc_t *buf, uint16_t n);
mb_err_t mb_put(mb_desc_t *buf, uint16_t n, uint8_t **out_tail);
mb_err_t mb_trim(mb_desc_t *buf, uint16_t new_len);
mb_err_t mb_reserve(mb_desc_t *buf, uint16_t n);

#endif /* MB_BUF_H */
