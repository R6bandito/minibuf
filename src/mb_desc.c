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

mb_err_t mb_desc_pool_init(mb_desc_pool_t *dp, mb_desc_t *storage, uint16_t count)
{
    /*
     * TODO [2.1] 初始化描述符池空闲链表
     *
     * 步骤提示：
     * 1. 参数校验：dp、storage 不能为 NULL，且 count > 0。否则返回 MB_E_INVAL。
     * 2. 遍历 i = 0 .. count - 1：
     *      storage[i].next    = (i + 1u < count) ? &storage[i + 1u] : NULL;
     *      storage[i].blk     = NULL;
     *      storage[i].off     = 0u;
     *      storage[i].len     = 0u;
     *      storage[i].tot_len = 0u;
     *      storage[i].flags   = 0u;
     *      storage[i].state   = MB_STATE_FREE;
     * 3. 初始化 dp：
     *      dp->storage   = storage;
     *      dp->free_head = &storage[0];
     *      dp->total     = count;
     *      dp->free_cnt  = count;
     *      dp->min_free  = count;
     * 4. 返回 MB_OK。
     */
    (void)dp;
    (void)storage;
    (void)count;
    return MB_E_INVAL;
}

bool mb_desc_is_valid_ptr(const mb_desc_pool_t *dp, const mb_desc_t *d)
{
    /*
     * TODO [2.2] 检查指针 d 是否是本描述符池中合法对齐的槽位地址
     *
     * 步骤提示：
     * 1. 若 dp、dp->storage、d 任一为 NULL，返回 false。
     * 2. 用 uintptr_t 计算区间：
     *      base = (uintptr_t)dp->storage
     *      end  = base + (size_t)dp->total * sizeof(mb_desc_t)
     *      p    = (uintptr_t)d
     * 3. 判断 p >= base && p < end && ((p - base) % sizeof(mb_desc_t)) == 0。
     */
    (void)dp;
    (void)d;
    return false;
}

mb_desc_t *mb_desc_pool_pop(mb_desc_pool_t *dp)
{
    /*
     * TODO [2.3] 弹出一个空闲描述符
     *
     * 步骤提示：
     * 1. 若 dp == NULL 或 dp->free_head == NULL 或 dp->free_cnt == 0，返回 NULL。
     * 2. 取出链头 d = dp->free_head：
     *      dp->free_head = d->next;
     *      dp->free_cnt--;
     *      若 dp->free_cnt < dp->min_free，更新 dp->min_free = dp->free_cnt;
     * 3. 设置 d->next = NULL; d->state = MB_STATE_OWNED; 并返回 d。
     */
    (void)dp;
    return NULL;
}

mb_err_t mb_desc_pool_push(mb_desc_pool_t *dp, mb_desc_t *d)
{
    /*
     * TODO [2.4] 归还描述符到空闲链（带野指针与二次释放检测）
     *
     * 步骤提示：
     * 1. 若 !mb_desc_is_valid_ptr(dp, d)，返回 MB_E_INVAL。
     * 2. 若 d->state == MB_STATE_FREE，说明二次释放，返回 MB_E_STATE。
     * 3. 清空字段：
     *      d->blk = NULL; d->off = 0u; d->len = 0u; d->tot_len = 0u;
     *      d->flags = 0u; d->state = MB_STATE_FREE;
     * 4. LIFO 压回空闲链：
     *      d->next = dp->free_head;
     *      dp->free_head = d;
     *      dp->free_cnt++;
     * 5. 返回 MB_OK。
     */
    (void)dp;
    (void)d;
    return MB_E_INVAL;
}
