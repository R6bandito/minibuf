#include "mb_desc.h"

/*
 * ============================================================================
 * 第 2 步练习：描述符池 (mb_desc.c)
 * 对应架构文档：3.5、4.2 节
 *
 * 核心思路：
 *   - 描述符位于普通高速 SRAM，空闲时直接复用 next 字段串成侵入式单链表。
 *   - 用 state = MB_STATE_FREE (0x00) / MB_STATE_OWNED (0x5A) 标识状态，
 *     配合地址范围与对齐检查，能低成本拦截二次释放和野指针。
 * ============================================================================
 */

mb_err_t mb_desc_pool_init(mb_desc_pool_t *dp, mb_desc_t *storage, uint16_t count) {
    uint16_t i;
    if ((dp == NULL) || (storage == NULL) || (count == 0u)) 
        return MB_E_INVAL;

    for (i = 0u; i < count; i++) {
        storage[i].next    = ((uint32_t)i + 1u < (uint32_t)count) ? &storage[i + 1u] : NULL;    /* 链表上最后一个desc的next为NULL. */
        storage[i].blk     = NULL;
        storage[i].off     = 0u;
        storage[i].len     = 0u;
        storage[i].tot_len = 0u;
        storage[i].flags   = 0u;
        storage[i].state   = MB_STATE_FREE;
    }

    dp->storage   = storage;
    dp->free_head = &storage[0];
    dp->total     = count;
    dp->free_cnt  = count;
    dp->min_free  = count;

    return MB_OK;
}

bool mb_desc_is_valid_ptr(const mb_desc_pool_t *dp, const mb_desc_t *d) {
    uintptr_t base_addr;
    uintptr_t end_addr;
    uintptr_t p;
    if ((dp == NULL) || (dp->storage == NULL) || (d == NULL)) 
        return false;

    base_addr = (uintptr_t)dp->storage;     /* 校验区间与结构体对齐，避免对野指针做指针比较触发未定义行为. */
    end_addr  = base_addr + (size_t)dp->total * sizeof(mb_desc_t);
    p         = (uintptr_t)d;
    if ((p < base_addr) || (p >= end_addr)) 
        return false;

    return (((p - base_addr) % sizeof(mb_desc_t)) == 0u);
}

mb_desc_t *mb_desc_pool_pop(mb_desc_pool_t *dp) {
    mb_desc_t *d;   
    if ((dp == NULL) || (dp->free_head == NULL) || (dp->free_cnt == 0u)) 
        return NULL;    /* 空池或指针无效，返回 */

    /* O(1) 弹出侵入式空闲链头，并更新最低水位 */
    d = dp->free_head;
    dp->free_head = d->next;
    dp->free_cnt--;
    if (dp->free_cnt < dp->min_free) 
        dp->min_free = dp->free_cnt;
    d->next  = NULL;        /* 从空闲链取出，并更新状态到OWNED. */
    d->state = MB_STATE_OWNED;

    return d;
}

mb_err_t mb_desc_pool_push(mb_desc_pool_t *dp, mb_desc_t *d) {
    if (!mb_desc_is_valid_ptr(dp, d))       /* 拦住野指针和未对齐指针 */
        return MB_E_INVAL;  
    if (d->state == MB_STATE_FREE)  /* 不允许重复释放 */
        return MB_E_STATE;
    if (dp->free_cnt >= dp->total)      /* 空闲数不应超过总数 */
        return MB_E_STATE;

    d->blk     = NULL;      /* 清空字段，防止残留旧 blk/len/flags 信息 */
    d->off     = 0u;
    d->len     = 0u;
    d->tot_len = 0u;
    d->flags   = 0u;
    d->state   = MB_STATE_FREE;

    d->next       = dp->free_head;      /* LIFO 头插回侵入式空闲栈 */
    dp->free_head = d;
    dp->free_cnt++;
    return MB_OK;
}
