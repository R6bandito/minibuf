#ifndef MB_DESC_H
#define MB_DESC_H

#include "mb_pool.h"
#include "mb_types.h"

/*
 * 缓冲区描述符（视图对象，对应架构文档 4.2 节）
 *
 * 注意大小差异：
 * - 在 32 位 MCU 上（指针 4B）：sizeof(mb_desc_t) == 16 字节
 * - 在 64 位 PC 主机上（指针 8B）：sizeof(mb_desc_t) == 24 字节
 *
 * 规则：描述符永远独占，不做引用计数；引用计数在 blk 指向的数据块上。
 */
typedef struct mb_desc {
    struct mb_desc *next;    /* 已分配：链中下一段；空闲：空闲链下一项 */
    mb_blk_hdr_t   *blk;     /* 指向数据块控制头（已分配时非空） */
    uint16_t        off;     /* 数据起点相对块基址的偏移（即 Headroom） */
    uint16_t        len;     /* 本段有效数据长度 */
    uint16_t        tot_len; /* 整条链总长度（仅头段有效） */
    uint8_t         flags;   /* MB_DF_* */
    uint8_t         state;   /* MB_STATE_* */
} mb_desc_t;

/* 描述符池（侵入式指针空闲链） */
typedef struct mb_desc_pool {
    mb_desc_t *storage;      /* 静态数组首地址 */
    mb_desc_t *free_head;    /* 空闲链头指针 */
    uint16_t   total;        /* 描述符总数 */
    uint16_t   free_cnt;     /* 当前空闲数量 */
    uint16_t   min_free;     /* 历史最低水位 */
} mb_desc_pool_t;

/* --- 第 2 步练习：请在 src/mb_desc.c 中实现以下 4 个函数 --- */

mb_err_t mb_desc_pool_init(mb_desc_pool_t *dp, mb_desc_t *storage, uint16_t count);

mb_desc_t *mb_desc_pool_pop(mb_desc_pool_t *dp);

mb_err_t mb_desc_pool_push(mb_desc_pool_t *dp, mb_desc_t *d);

bool mb_desc_is_valid_ptr(const mb_desc_pool_t *dp, const mb_desc_t *d);

#endif /* MB_DESC_H */
