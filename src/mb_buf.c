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
static void mb_report_err(mb_err_t code, const void *obj, const char *site) {
    g_core.err_cnt++;
    g_core.last_err = code;
    if (g_core.on_error != NULL) 
        g_core.on_error(code, obj, site);
}

/* 初始化 MiniBuf 全局核心与所有静态池 */
mb_err_t mb_init(const mb_init_cfg_t *cfg) {
    uint8_t i;
    mb_err_t err;
    memset(&g_core, 0, sizeof(g_core));
    if ((cfg == NULL) || (cfg->pools == NULL) || (cfg->pool_rts == NULL) || (cfg->desc_storage == NULL) ||
            (cfg->npools == 0u) || (cfg->npools > MB_MAX_POOLS) || (cfg->desc_count == 0u)) 
        return MB_E_INVAL;

    /* 校验池按 blk_size 升序排列，并逐个初始化 */
    for (i = 0u; i < cfg->npools; i++) {
        uint16_t reserve = 0u;
        if (cfg->pools[i].src_id != i) 
            return MB_E_INVAL;
        if ((i > 0u) && (cfg->pools[i].blk_size < cfg->pools[i - 1u].blk_size)) 
            return MB_E_INVAL;
        if (cfg->pool_reserves != NULL) 
            reserve = cfg->pool_reserves[i];
        err = mb_pool_init(&cfg->pools[i], &cfg->pool_rts[i], reserve);
        if (err != MB_OK) 
            return err;
    }

    err = mb_desc_pool_init(&g_core.desc_pool, cfg->desc_storage, cfg->desc_count); /* 初始化描述符池. */
    if (err != MB_OK) 
        return err;
    g_core.pools       = cfg->pools;
    g_core.pool_rts    = cfg->pool_rts;
    g_core.npools      = cfg->npools;
    g_core.on_error    = cfg->on_error;
    g_core.initialized = true;

    return MB_OK;
}

/* 只读获取全局核心状态（供测试与诊断使用） */
const mb_core_t *mb_core_get(void) {
    return &g_core;
}

/* 根据块控制头计算 Payload 基址 */
uint8_t *mb_blk_base(const mb_blk_hdr_t *blk) {
    if (!g_core.initialized || (blk == NULL) || (blk->src_id >= g_core.npools)) 
        return NULL;
    return mb_pool_blk_base(&g_core.pools[blk->src_id], blk);
}

/* 根据块控制头获取块总容量 */
uint16_t mb_blk_cap(const mb_blk_hdr_t *blk) {
    if (!g_core.initialized || (blk == NULL) || (blk->src_id >= g_core.npools)) 
        return 0u;
    return g_core.pools[blk->src_id].blk_size;
}

/* 内部写权限判定（供 mb_is_writable / mb_push / mb_put / mb_reserve 复用） */
static mb_err_t mb_check_writable(const mb_desc_t *seg) {
    if ((seg == NULL) || (seg->blk == NULL)) 
        return MB_E_INVAL;
    if ((seg->blk->bflags & MB_BF_DEV_OWNED) != 0u) 
        return MB_E_BUSY;
    if (((seg->flags & MB_DF_VIEW_RO) != 0u) || ((seg->blk->bflags & MB_BF_RO) != 0u)) 
        return MB_E_RO;
    if (seg->blk->ref_or_next != 1u) 
        return MB_E_SHARED;
    return MB_OK;
}

bool mb_is_writable(const mb_desc_t *seg) {
    /* 全局唯一无锁判据：!(VIEW_RO) && ref==1 && !(RO | DEV_OWNED) */
    return (mb_check_writable(seg) == MB_OK);
}

mb_err_t mb_alloc(uint16_t size, uint16_t headroom, uint8_t alloc_flags, mb_desc_t **out) {
    uint32_t need;
    mb_crit_state_t cs;
    mb_blk_hdr_t *blk = NULL;
    mb_desc_t *d = NULL;
    uint8_t i;
    if (out != NULL) 
        *out = NULL;
    if (!g_core.initialized || (out == NULL)) 
        return MB_E_INVAL;
    need = (uint32_t)size + (uint32_t)headroom;     /* 用 uint32_t 计算总需求，防 uint16_t 加法回绕溢出 */
    if (need > 0xFFFFu) 
        return MB_E_OVERFLOW;

    MB_CRIT_ENTER(cs);
    if (g_core.desc_pool.free_cnt == 0u) {
        MB_CRIT_EXIT(cs);       /* 描述符不够. 出临界返回. */
        return MB_E_NODESC;
    }

    for (i = 0u; i < g_core.npools; i++) {
        mb_err_t err;
        if ((uint32_t)g_core.pools[i].blk_size < need)  
            continue;       /* 该池中，块大小不够需求. 继续看接下来的池. */
        if (((alloc_flags & MB_ALLOC_DMA) != 0u) &&
            ((g_core.pools[i].attr & MB_POOL_ATTR_DMA) == 0u))  
            continue;       /* 非DMA能够使用内存池，返回. */
        err = mb_pool_alloc_blk(&g_core.pools[i], &g_core.pool_rts[i], alloc_flags, &blk);
        if (err == MB_OK) 
            break;
        if ((alloc_flags & MB_ALLOC_FALLBACK_UP) == 0u)     /* 命中规格但分配失败时：带 FALLBACK_UP 允许升级到更大池 */
            break;
    }

    if (blk == NULL) {      /* 整个池看完了没有合适的. 返回. */
        MB_CRIT_EXIT(cs);
        return MB_E_NOMEM;
    }

    d = mb_desc_pool_pop(&g_core.desc_pool);    /* 获取block描述符desc. */
    if (d == NULL) {
        /* 获取失败，回滚，绝不漏块 */
        (void)mb_pool_free_blk(&g_core.pools[blk->src_id], &g_core.pool_rts[blk->src_id], blk);
        MB_CRIT_EXIT(cs);
        return MB_E_NODESC;
    }
    MB_CRIT_EXIT(cs);

    d->next    = NULL;
    d->blk     = blk;
    d->off     = headroom;
    d->len     = size;
    d->tot_len = size;
    d->flags   = MB_DF_HEAD;
    d->state   = MB_STATE_OWNED;

    *out = d;
    return MB_OK;
}

void mb_free(mb_desc_t *head) {
    mb_desc_t *seg;
    if (head == NULL)   /* NULL空操作. */
        return;
    if (!g_core.initialized || !mb_desc_is_valid_ptr(&g_core.desc_pool, head)) {        /* 检查传入的地址是否合法. */
        mb_report_err(MB_E_INVAL, head, "mb_free");
        return;
    }
    if ((head->state != MB_STATE_OWNED) || ((head->flags & MB_DF_HEAD) == 0u)) {    /* 检查传入状态是否为OWNED已分配且为HEAD首描述符. */
        mb_report_err(MB_E_STATE, head, "mb_free");
        return;
    }

    seg = head;
    while (seg != NULL) {   /*逐段回收，每段独立进出一次临界区（保证长链也不会拉长关中断时间） */
        mb_desc_t *next = seg->next;
        mb_blk_hdr_t *blk = seg->blk;
        mb_crit_state_t cs;
        MB_CRIT_ENTER(cs);
        if ((blk != NULL) && (blk->src_id < g_core.npools)) {
            if (blk->ref_or_next > 0u) {    /* 操作引用计数. 等到引用计数归0再物理释放. */
                blk->ref_or_next--;
                if (blk->ref_or_next == 0u) 
                    (void)mb_pool_free_blk(&g_core.pools[blk->src_id], &g_core.pool_rts[blk->src_id], blk);
            } else {
                mb_report_err(MB_E_STATE, blk, "mb_free_ref0");
            }
        }
        (void)mb_desc_pool_push(&g_core.desc_pool, seg);    /* 将描述符挂回链表. */
        MB_CRIT_EXIT(cs);
        seg = next;
    }
}

/* 获取该描述符管理的payload起始地址. */
uint8_t *mb_data(const mb_desc_t *seg) {
    uint8_t *base;
    uint16_t cap;
    if ((seg == NULL) || (seg->blk == NULL)) 
        return NULL;
    base = mb_blk_base(seg->blk);
    cap  = mb_blk_cap(seg->blk);
    if ((base == NULL) || (seg->off > cap)) 
        return NULL;
    return base + seg->off;
}

/* 获取该描述符管理的payload长度. */
uint16_t mb_len(const mb_desc_t *seg) {
    return (seg != NULL) ? seg->len : 0u;
}

uint16_t mb_tot_len(const mb_desc_t *buf) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) /* tot_len 仅在头段有效，非头段返回 0 防误读 */
        return 0u;
    return buf->tot_len;
}

uint16_t mb_headroom(const mb_desc_t *seg) {
    if (!mb_is_writable(seg))    /* 不可写（共享/只读/DMA 占用）时必须返回 0，杜绝调用方尝试向前扩张 */
        return 0u;
    return seg->off;
}

uint16_t mb_tailroom(const mb_desc_t *seg) {
    uint16_t cap;
    uint32_t used;
    if (!mb_is_writable(seg)) 
        return 0u;
    cap  = mb_blk_cap(seg->blk);
    used = (uint32_t)seg->off + (uint32_t)seg->len;
    return (used < (uint32_t)cap) ? (uint16_t)((uint32_t)cap - used) : 0u;
}

/* 向前扩张视图（在 Headroom 里加协议头；需可写） */
mb_err_t mb_push(mb_desc_t *buf, uint16_t n, uint8_t **out_data) {
    mb_err_t err;
    if (out_data != NULL) 
        *out_data = NULL;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    err = mb_check_writable(buf);   /* 扩张会触及视图外空间，必须独占可写 */
    if (err != MB_OK) 
        return err;
    if (buf->off < n) 
        return MB_E_NOROOM;
    if (((uint32_t)buf->tot_len + (uint32_t)n) > 0xFFFFu) 
        return MB_E_OVERFLOW;

    buf->off     = (uint16_t)(buf->off - n);
    buf->len     = (uint16_t)(buf->len + n);
    buf->tot_len = (uint16_t)(buf->tot_len + n);
    if (out_data != NULL) 
        *out_data = mb_data(buf);
    return MB_OK;
}

/* 向后收缩视图（剥协议头；只读/共享视图也允许，因不会暴露或改写视图外数据） */
mb_err_t mb_pull(mb_desc_t *buf, uint16_t n) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    if (buf->len < n) 
        return MB_E_RANGE;

    buf->off     = (uint16_t)(buf->off + n);
    buf->len     = (uint16_t)(buf->len - n);
    buf->tot_len = (uint16_t)(buf->tot_len - n);
    return MB_OK;
}

/* 在尾部追加数据空间（里程碑 1 为单段，作用于 buf 自身；需可写） */
mb_err_t mb_put(mb_desc_t *buf, uint16_t n, uint8_t **out_tail) {
    mb_err_t err;
    uint8_t *old_end;
    if (out_tail != NULL) 
        *out_tail = NULL;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    err = mb_check_writable(buf);
    if (err != MB_OK) 
        return err;
    if (mb_tailroom(buf) < n) 
        return MB_E_NOROOM;
    if (((uint32_t)buf->tot_len + (uint32_t)n) > 0xFFFFu) 
        return MB_E_OVERFLOW;

    old_end      = mb_data(buf) + buf->len; /* 先记下旧末尾，再扩长度 */
    buf->len     = (uint16_t)(buf->len + n);
    buf->tot_len = (uint16_t)(buf->tot_len + n);
    if (out_tail != NULL) 
        *out_tail = old_end;
    return MB_OK;
}

/* 截断缓冲区长度（视图缩小，只读/共享视图也允许） */
mb_err_t mb_trim(mb_desc_t *buf, uint16_t new_len) {
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    if (new_len > buf->tot_len) 
        return MB_E_RANGE;

    buf->len     = new_len;
    buf->tot_len = new_len;
    return MB_OK;
}

/* 在空缓冲区上调整 Headroom 预留（仅 len == 0 且可写时允许） */
mb_err_t mb_reserve(mb_desc_t *buf, uint16_t n) {
    mb_err_t err;
    uint16_t cap;
    if ((buf == NULL) || ((buf->flags & MB_DF_HEAD) == 0u)) 
        return MB_E_INVAL;
    if (buf->len != 0u) 
        return MB_E_STATE;
    err = mb_check_writable(buf);
    if (err != MB_OK) 
        return err;
    cap = mb_blk_cap(buf->blk);
    if (((uint32_t)buf->off + (uint32_t)n) > (uint32_t)cap) 
        return MB_E_NOROOM;

    buf->off = (uint16_t)(buf->off + n);
    return MB_OK;
}
