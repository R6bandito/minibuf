#include "mb_buf.h"

#include <string.h>

/*
 * ============================================================================
 * 第 3 步练习：缓冲区核心视图层 (mb_buf.c)
 * 对应架构文档：3.7、4.3、4.6、5.1、5.3、5.4 节
 *
 * 本文件中已为你搭好：
 *   - 全局核心对象 g_core
 *   - mb_report_err() 统一错误上报辅助函数
 *   - mb_init()、mb_core_get()、mb_blk_base()、mb_blk_cap()
 *
 * 请完成下方标记 TODO [3.x] 的核心 API。
 * ============================================================================
 */

static mb_core_t g_core;

/* 统一错误上报（记录错误次数和最近错误码，并回调用户钩子） */
#if defined(__GNUC__)
__attribute__((unused))
#endif
static void mb_report_err(mb_err_t code, const void *obj, const char *site)
{
    g_core.err_cnt++;
    g_core.last_err = code;
    if (g_core.on_error != NULL) {
        g_core.on_error(code, obj, site);
    }
}

/* 框架已实现：初始化 MiniBuf 全局核心与所有静态池 */
mb_err_t mb_init(const mb_init_cfg_t *cfg)
{
    uint8_t i;
    mb_err_t err;

    memset(&g_core, 0, sizeof(g_core));

    if ((cfg == NULL) ||
        (cfg->pools == NULL) ||
        (cfg->pool_rts == NULL) ||
        (cfg->desc_storage == NULL) ||
        (cfg->npools == 0u) ||
        (cfg->npools > MB_MAX_POOLS) ||
        (cfg->desc_count == 0u)) {
        return MB_E_INVAL;
    }

    /* 校验池按 blk_size 升序排列，并逐个初始化 */
    for (i = 0u; i < cfg->npools; i++) {
        uint16_t reserve = 0u;

        if (cfg->pools[i].src_id != i) {
            return MB_E_INVAL;
        }
        if ((i > 0u) && (cfg->pools[i].blk_size < cfg->pools[i - 1u].blk_size)) {
            return MB_E_INVAL;
        }
        if (cfg->pool_reserves != NULL) {
            reserve = cfg->pool_reserves[i];
        }
        err = mb_pool_init(&cfg->pools[i], &cfg->pool_rts[i], reserve);
        if (err != MB_OK) {
            return err;
        }
    }

    err = mb_desc_pool_init(&g_core.desc_pool, cfg->desc_storage, cfg->desc_count);
    if (err != MB_OK) {
        return err;
    }

    g_core.pools       = cfg->pools;
    g_core.pool_rts    = cfg->pool_rts;
    g_core.npools      = cfg->npools;
    g_core.on_error    = cfg->on_error;
    g_core.initialized = true;
    return MB_OK;
}

/* 框架已实现：只读获取全局核心状态（供测试与诊断使用） */
const mb_core_t *mb_core_get(void)
{
    return &g_core;
}

/* 框架已实现：根据块控制头计算 Payload 基址 */
uint8_t *mb_blk_base(const mb_blk_hdr_t *blk)
{
    if (!g_core.initialized || (blk == NULL) || (blk->src_id >= g_core.npools)) {
        return NULL;
    }
    return mb_pool_blk_base(&g_core.pools[blk->src_id], blk);
}

/* 框架已实现：根据块控制头获取块总容量 */
uint16_t mb_blk_cap(const mb_blk_hdr_t *blk)
{
    if (!g_core.initialized || (blk == NULL) || (blk->src_id >= g_core.npools)) {
        return 0u;
    }
    return g_core.pools[blk->src_id].blk_size;
}

/*
 * 建议自己写一个内部辅助函数（供 mb_push / mb_put / mb_reserve / mb_is_writable 复用）：
 *   static mb_err_t mb_check_writable(const mb_desc_t *seg)
 * 判定优先级建议：
 *   1. seg == NULL || seg->blk == NULL -> MB_E_INVAL
 *   2. (seg->blk->bflags & MB_BF_DEV_OWNED) != 0u -> MB_E_BUSY
 *   3. (seg->flags & MB_DF_VIEW_RO) != 0u || (seg->blk->bflags & MB_BF_RO) != 0u -> MB_E_RO
 *   4. seg->blk->ref_or_next != 1u -> MB_E_SHARED
 *   5. 否则返回 MB_OK
 */

/* --- 以下是需要你完成的 TODO [3.x] --- */

bool mb_is_writable(const mb_desc_t *seg)
{
    /*
     * TODO [3.1] 写权限判定（全局唯一无锁判据）
     * 提示：直接调用上面的 mb_check_writable(seg) == MB_OK；
     *   即 !(VIEW_RO) && ref==1 && !(RO | DEV_OWNED)。
     */
    (void)seg;
    return false;
}

mb_err_t mb_alloc(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out)
{
    /*
     * TODO [3.2] 单段缓冲区分配（规格选择 + 微临界区原子申请）
     *
     * 步骤提示：
     * 1. 参数校验：若 !g_core.initialized 或 out == NULL，返回 MB_E_INVAL；先置 *out = NULL。
     * 2. 计算总需求并防 u16 溢出：
     *      uint32_t need = (uint32_t)size + (uint32_t)headroom;
     *      if (need > 0xFFFFu) return MB_E_OVERFLOW;
     * 3. 在临界区内完成"规格选择 + 弹描述符 + 弹块"（避免出现无描述符时漏块）：
     *      mb_crit_state_t cs;
     *      MB_CRIT_ENTER(cs);
     *      a) 先检查 g_core.desc_pool.free_cnt == 0，为空则退出临界区并返回 MB_E_NODESC。
     *      b) 按池下标 i = 0 .. g_core.npools - 1 升序扫描：
     *         - 若 g_core.pools[i].blk_size < need，跳过；
     *         - 若 (alloc_flags & MB_ALLOC_DMA) 且 !(g_core.pools[i].attr & MB_POOL_ATTR_DMA)，跳过；
     *         - 尝试 mb_pool_alloc_blk(&g_core.pools[i], &g_core.pool_rts[i], alloc_flags, &blk)：
     *           * 成功 -> 跳出循环！
     *           * 失败 -> 若 (alloc_flags & MB_ALLOC_FALLBACK_UP) 则继续试下一级更大池；
     *                     否则直接停止扫描（保留水位/耗尽时不允许越级，返回 MB_E_NOMEM）。
     *      c) 若找到 blk，再调用 d = mb_desc_pool_pop(&g_core.desc_pool)。
     *         （因为前面已检查 free_cnt > 0，此处理论上必成功；若异常失败务必调用 mb_pool_free_blk 回滚！）
     *      MB_CRIT_EXIT(cs);
     * 4. 临界区外初始化描述符字段（缩短关中断时间）：
     *      d->next    = NULL;
     *      d->blk     = blk;
     *      d->off     = headroom;
     *      d->len     = size;
     *      d->tot_len = size;
     *      d->flags   = MB_DF_HEAD;
     *      d->state   = MB_STATE_OWNED;
     * 5. *out = d; 返回 MB_OK。
     */
    (void)size;
    (void)headroom;
    (void)alloc_flags;
    if (out != NULL) {
        *out = NULL;
    }
    return MB_E_INVAL;
}

void mb_free(mb_desc_t *head)
{
    /*
     * TODO [3.3] 释放整条缓冲区链（永远消费；NULL 视为空操作）
     *
     * 步骤提示：
     * 1. 若 head == NULL，直接 return。
     * 2. 校验头段合法性：
     *    - !g_core.initialized 或 !mb_desc_is_valid_ptr(&g_core.desc_pool, head)
     *      -> mb_report_err(MB_E_INVAL, head, "mb_free"); return;
     *    - head->state != MB_STATE_OWNED 或 (head->flags & MB_DF_HEAD) == 0u
     *      -> mb_report_err(MB_E_STATE, head, "mb_free"); return;
     * 3. 逐段循环释放（每段独立进出一次临界区，保证关中断时间有界！）：
     *      mb_desc_t *seg = head;
     *      while (seg != NULL) {
     *          mb_desc_t *next = seg->next;
     *          mb_blk_hdr_t *blk = seg->blk;
     *          mb_crit_state_t cs;
     *          MB_CRIT_ENTER(cs);
     *          if (blk != NULL && blk->src_id < g_core.npools) {
     *              if (blk->ref_or_next > 0u) {
     *                  blk->ref_or_next--;
     *                  if (blk->ref_or_next == 0u) {
     *                      (void)mb_pool_free_blk(&g_core.pools[blk->src_id],
     *                                             &g_core.pool_rts[blk->src_id],
     *                                             blk);
     *                  }
     *              } else {
     *                  mb_report_err(MB_E_STATE, blk, "mb_free_ref0");
     *              }
     *          }
     *          (void)mb_desc_pool_push(&g_core.desc_pool, seg);
     *          MB_CRIT_EXIT(cs);
     *          seg = next;
     *      }
     */
    (void)head;
}

uint8_t *mb_data(const mb_desc_t *seg)
{
    /*
     * TODO [3.4] 返回当前段有效数据的起始指针（base + off）
     * 提示：seg 或 seg->blk 无效（或 mb_blk_base 返回 NULL）时返回 NULL。
     */
    (void)seg;
    return NULL;
}

uint16_t mb_len(const mb_desc_t *seg)
{
    /* TODO [3.5] 返回本段有效字节数；seg 为 NULL 时返回 0 */
    (void)seg;
    return 0u;
}

uint16_t mb_tot_len(const mb_desc_t *buf)
{
    /* TODO [3.6] 返回整条链总长度（头段有效）；buf 为 NULL 时返回 0 */
    (void)buf;
    return 0u;
}

uint16_t mb_headroom(const mb_desc_t *seg)
{
    /*
     * TODO [3.7] 返回可用 Headroom 字节数
     * 提示：如果 !mb_is_writable(seg)，必须返回 0！否则返回 seg->off。
     */
    (void)seg;
    return 0u;
}

uint16_t mb_tailroom(const mb_desc_t *seg)
{
    /*
     * TODO [3.8] 返回可用 Tailroom 字节数
     * 提示：如果 !mb_is_writable(seg)，必须返回 0！
     *       否则 cap = mb_blk_cap(seg->blk)，若 cap >= seg->off + seg->len 返回 cap - seg->off - seg->len，否则 0。
     */
    (void)seg;
    return 0u;
}

mb_err_t mb_push(mb_desc_t *buf, uint16_t n, uint8_t **out_data)
{
    /*
     * TODO [3.9] 向前扩张视图（在 Headroom 里加协议头）
     *
     * 步骤提示：
     * 1. 若 out_data != NULL 先置 *out_data = NULL；检查 buf 非空且含 MB_DF_HEAD。
     * 2. 用 mb_check_writable(buf) 检查可写权限（失败直接返回 E_BUSY/E_RO/E_SHARED）。
     * 3. 检查 Headroom：if (buf->off < n) return MB_E_NOROOM;
     * 4. 检查 tot_len 溢出：if ((uint32_t)buf->tot_len + n > 0xFFFFu) return MB_E_OVERFLOW;
     * 5. 更新视图：buf->off -= n; buf->len += n; buf->tot_len += n;
     * 6. 若 out_data != NULL，设置 *out_data = mb_data(buf);
     * 7. 返回 MB_OK。
     */
    (void)buf;
    (void)n;
    if (out_data != NULL) {
        *out_data = NULL;
    }
    return MB_E_INVAL;
}

mb_err_t mb_pull(mb_desc_t *buf, uint16_t n)
{
    /*
     * TODO [3.10] 向后收缩视图（剥协议头）
     *
     * 思考：为什么 pull 允许在只读/共享视图上执行？
     * 因为它只缩小当前描述符的视图，不会暴露或改写视图外的数据！
     *
     * 步骤提示：
     * 1. 检查 buf 非空且含 MB_DF_HEAD，否则返回 MB_E_INVAL。
     * 2. 检查首段长度：if (buf->len < n) return MB_E_RANGE;
     * 3. 更新视图：buf->off += n; buf->len -= n; buf->tot_len -= n;
     * 4. 返回 MB_OK。
     */
    (void)buf;
    (void)n;
    return MB_E_INVAL;
}

mb_err_t mb_put(mb_desc_t *buf, uint16_t n, uint8_t **out_tail)
{
    /*
     * TODO [3.11] 在尾部追加数据空间（里程碑 1 为单段，作用于 buf 自身）
     *
     * 步骤提示：
     * 1. 若 out_tail != NULL 先置 *out_tail = NULL；检查 buf 非空且含 MB_DF_HEAD。
     * 2. 用 mb_check_writable(buf) 检查可写权限。
     * 3. 检查 Tailroom：if (mb_tailroom(buf) < n) return MB_E_NOROOM;
     * 4. 检查 tot_len 溢出：if ((uint32_t)buf->tot_len + n > 0xFFFFu) return MB_E_OVERFLOW;
     * 5. 记录追加区起点 old_end = mb_data(buf) + buf->len;
     * 6. 更新视图：buf->len += n; buf->tot_len += n;
     * 7. 若 out_tail != NULL，设置 *out_tail = old_end;
     * 8. 返回 MB_OK。
     */
    (void)buf;
    (void)n;
    if (out_tail != NULL) {
        *out_tail = NULL;
    }
    return MB_E_INVAL;
}

mb_err_t mb_trim(mb_desc_t *buf, uint16_t new_len)
{
    /*
     * TODO [3.12] 截断缓冲区长度（视图缩小，只读视图也允许）
     *
     * 步骤提示：
     * 1. 检查 buf 非空且含 MB_DF_HEAD，否则返回 MB_E_INVAL。
     * 2. 若 new_len > buf->tot_len，返回 MB_E_RANGE。
     * 3. 单段语义：buf->len = new_len; buf->tot_len = new_len; 返回 MB_OK。
     */
    (void)buf;
    (void)new_len;
    return MB_E_INVAL;
}

mb_err_t mb_reserve(mb_desc_t *buf, uint16_t n)
{
    /*
     * TODO [3.13] 在空缓冲区上调整 Headroom 预留（off += n）
     *
     * 步骤提示：
     * 1. 检查 buf 非空且含 MB_DF_HEAD，否则返回 MB_E_INVAL。
     * 2. 只有空缓冲区才允许 reserve：if (buf->len != 0u) return MB_E_STATE;
     * 3. 用 mb_check_writable(buf) 检查可写权限。
     * 4. 检查空间：cap = mb_blk_cap(buf->blk)；if ((uint32_t)buf->off + n > cap) return MB_E_NOROOM;
     * 5. buf->off += n; 返回 MB_OK。
     */
    (void)buf;
    (void)n;
    return MB_E_INVAL;
}
