#ifndef MB_POOL_H
#define MB_POOL_H

#include "mb_cfg.h"
#include "mb_types.h"

/*
 * 数据块带外控制头（4 字节，对应架构文档 4.3 节）
 *
 * 与 Payload 块按索引 1:1 对应：ctrl[i] <--> base + i * blk_size
 * - 块空闲时（bflags 含 MB_BF_FREE）：ref_or_next 存放空闲链下一项索引（MB_FREE_END 表示链尾）
 * - 块已分配时：ref_or_next 存放引用计数（1..65535）
 */
typedef struct mb_blk_hdr {
    uint16_t ref_or_next;
    uint8_t  src_id;
    uint8_t  bflags;
} mb_blk_hdr_t;

MB_STATIC_ASSERT(sizeof(mb_blk_hdr_t) == 4, blk_hdr_must_be_4_bytes);

/* 固定块池配置（只读，实际 MCU 上可放入 Flash） */
typedef struct mb_pool_cfg {
    uint8_t      *base;      /* Payload 区基址 */
    mb_blk_hdr_t *ctrl;      /* 带外控制表基址（长度 count） */
    uint16_t      blk_size;  /* 单个 Payload 块字节数 */
    uint16_t      count;     /* 块数量（必须 < MB_FREE_END） */
    uint8_t       attr;      /* MB_POOL_ATTR_* */
    uint8_t       src_id;    /* 池编号（0..N-1） */
} mb_pool_cfg_t;

/* 固定块池运行时状态（位于 RAM） */
typedef struct mb_pool_rt {
    uint16_t free_head;      /* 空闲链头索引（MB_FREE_END 表示空） */
    uint16_t free_cnt;       /* 当前空闲块数 */
    uint16_t min_free;       /* 历史最低空闲水位 */
    uint16_t reserve;        /* 保留水位：普通分配不得低于此值 */
    uint32_t fail_cnt;       /* 分配失败计数 */
    uint32_t alloc_cnt;      /* 累计分配成功计数 */
} mb_pool_rt_t;

/* --- 第 1 步练习：请在 src/mb_pool.c 中实现以下 6 个函数 --- */

mb_err_t mb_pool_init(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint16_t reserve);

mb_err_t mb_pool_alloc_blk(const mb_pool_cfg_t *cfg,
                           mb_pool_rt_t *rt,
                           uint8_t alloc_flags,
                           mb_blk_hdr_t **out_hdr);

mb_err_t mb_pool_free_blk(const mb_pool_cfg_t *cfg,
                          mb_pool_rt_t *rt,
                          mb_blk_hdr_t *hdr);

uint8_t *mb_pool_blk_base(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr);

uint16_t mb_pool_blk_index(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr);

mb_blk_hdr_t *mb_pool_hdr_from_addr(const mb_pool_cfg_t *cfg, const void *addr);

#endif /* MB_POOL_H */
