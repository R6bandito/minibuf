#include "mb_pool.h"

/*
 * ============================================================================
 * 第 1 步练习：带外固定块池引擎 (mb_pool.c)
 * 对应架构文档：3.2、3.5、3.7、4.3、4.5 节
 *
 * 核心思路：
 *   - 元数据不写进 Payload 块内部，而是放在独立的 ctrl[count] 控制表里。
 *   - 空闲时 ctrl[i].ref_or_next 存下一空闲块索引（链尾为 MB_FREE_END），
 *     且 ctrl[i].bflags 置 MB_BF_FREE。
 *   - 分配时 ctrl[i].ref_or_next 存引用计数（刚分配为 1），并清除 MB_BF_FREE。
 *   - 静态属性位（MB_BF_DMA / MB_BF_CACHED）由 cfg->attr 映射过来，
 *     在 alloc/free 过程中必须保留，只改 MB_BF_FREE 和 MB_BF_DEV_OWNED。
 * ============================================================================
 */

/* 辅助函数：将池属性 MB_POOL_ATTR_* 映射为块静态标志 MB_BF_* */
static uint8_t pool_attr_to_bflags(uint8_t attr) {
    uint8_t bf = 0u;
    if ((attr & MB_POOL_ATTR_DMA) != 0u) {
        bf |= MB_BF_DMA;
    }
    if ((attr & MB_POOL_ATTR_CACHED) != 0u) {
        bf |= MB_BF_CACHED;
    }
    return bf;
}

mb_err_t mb_pool_init(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint16_t reserve) {
    uint8_t static_bf;
    uint16_t i;
    if ((cfg == NULL) || (rt == NULL) || (cfg->base == NULL) || (cfg->ctrl == NULL) || (cfg->blk_size == 0u) ||
            (cfg->count == 0u) || (cfg->count >= MB_FREE_END) || (reserve > cfg->count)) 
        return MB_E_INVAL;

    static_bf = pool_attr_to_bflags(cfg->attr);     /* 设置池子的属性标志(持久化) */

    for (i = 0u; i < cfg->count; i++) {             /* 在带外控制表里建立索引空闲链. */
        cfg->ctrl[i].ref_or_next = ((uint32_t)i + 1u < (uint32_t)cfg->count)
                                        ? (uint16_t)(i + 1u) : MB_FREE_END;
        cfg->ctrl[i].src_id      = cfg->src_id;
        cfg->ctrl[i].bflags      = (uint8_t)(MB_BF_FREE | static_bf);
    }

    rt->free_head = 0u;         /* 初始化池运行时状态. */
    rt->free_cnt  = cfg->count;
    rt->min_free  = cfg->count;
    rt->reserve   = reserve;
    rt->fail_cnt  = 0u;
    rt->alloc_cnt = 0u;
    return MB_OK;
}

mb_err_t mb_pool_alloc_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, uint8_t alloc_flags, mb_blk_hdr_t **out_hdr) {
    uint16_t idx;
    mb_blk_hdr_t *hdr;
    if (out_hdr != NULL)    /* 无论后面哪步失败，都先把输出指针清 NULL，防调用方拿到野值 */
        *out_hdr = NULL;
    if ((cfg == NULL) || (rt == NULL) || (cfg->ctrl == NULL) || (out_hdr == NULL)) 
        return MB_E_INVAL;
    if (((alloc_flags & MB_ALLOC_PRIO_CRITICAL) == 0u) && (rt->free_cnt <= rt->reserve)) {
        rt->fail_cnt++;         /* 普通请求不能动用最后 reserve 个"保命块" */
        return MB_E_NOMEM;
    }

    /* 空池检查（顺带防 free_head 损坏越界） */
    if ((rt->free_head == MB_FREE_END) ||
        (rt->free_cnt == 0u) ||
        (rt->free_head >= cfg->count)) {
        rt->fail_cnt++;
        return MB_E_NOMEM;
    }

    /* O(1) 弹出空闲链头，并更新 Dashboard (rt) 计数与最低水位 */
    idx = rt->free_head;
    hdr = &cfg->ctrl[idx];
    rt->free_head = hdr->ref_or_next;
    rt->free_cnt--;
    if (rt->free_cnt < rt->min_free) 
        rt->min_free = rt->free_cnt;    /* 更新最低水位. */
    rt->alloc_cnt++;

    /* 从"空闲"切到"在用"：ref_or_next 改存引用计数 1，清 FREE 但保留 DMA/CACHED 属性位 */
    hdr->ref_or_next = 1u;
    hdr->bflags &= (uint8_t)~MB_BF_FREE;
    *out_hdr = hdr;
    return MB_OK;
}

mb_err_t mb_pool_free_blk(const mb_pool_cfg_t *cfg, mb_pool_rt_t *rt, mb_blk_hdr_t *hdr) {
    uint16_t idx;
    if ((cfg == NULL) || (rt == NULL) || (hdr == NULL)) 
        return MB_E_INVAL;
    idx = mb_pool_blk_index(cfg, hdr);      /* 获取索引 */
    if (idx == MB_FREE_END) 
        return MB_E_INVAL;
    if ((hdr->bflags & MB_BF_FREE) != 0u)      /* 检测是否已空闲，如果已空闲不能再插一次 */
        return MB_E_STATE;
    if (rt->free_cnt >= cfg->count)         /* 空闲计数不应超过总块数 */
        return MB_E_STATE;

    /* LIFO 头插回空闲链. */
    hdr->ref_or_next = rt->free_head;
    rt->free_head    = idx;
    hdr->bflags     |= MB_BF_FREE;
    hdr->bflags     &= (uint8_t)~MB_BF_DEV_OWNED;   /* 保留 DMA/CACHED 等静态属性位 */
    rt->free_cnt++;
    return MB_OK;
}

uint16_t mb_pool_blk_index(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr) {
    uintptr_t base_addr;
    uintptr_t end_addr;
    uintptr_t p;
    uintptr_t offset;

    if ((cfg == NULL) || (cfg->ctrl == NULL) || (hdr == NULL)) {
        return MB_FREE_END;
    }

    /* 用 uintptr_t 做区间和对齐判断，避免对野指针做指针减法/比较触发未定义行为 */
    base_addr = (uintptr_t)cfg->ctrl;
    end_addr  = base_addr + (size_t)cfg->count * sizeof(mb_blk_hdr_t);
    p         = (uintptr_t)hdr;

    if ((p < base_addr) || (p >= end_addr)) {
        return MB_FREE_END;
    }

    offset = p - base_addr;
    if ((offset % sizeof(mb_blk_hdr_t)) != 0u) {
        return MB_FREE_END;
    }
    return (uint16_t)(offset / sizeof(mb_blk_hdr_t));
}

uint8_t *mb_pool_blk_base(const mb_pool_cfg_t *cfg, const mb_blk_hdr_t *hdr) {
    uint16_t idx;
    idx = mb_pool_blk_index(cfg, hdr);          /* 获取该块内存在池中的索引. */
    if ((idx == MB_FREE_END) || (cfg->base == NULL)) 
        return NULL;
    return cfg->base + (size_t)idx * (size_t)cfg->blk_size;
}

mb_blk_hdr_t *mb_pool_hdr_from_addr(const mb_pool_cfg_t *cfg, const void *addr) {
    uintptr_t base_addr;
    uintptr_t p;
    size_t total_bytes;
    size_t idx;
    if ((cfg == NULL) || (cfg->base == NULL) || (cfg->ctrl == NULL) ||
            (cfg->blk_size == 0u) || (addr == NULL)) 
        return NULL;
    base_addr   = (uintptr_t)cfg->base;
    p           = (uintptr_t)addr;
    total_bytes = (size_t)cfg->count * (size_t)cfg->blk_size;
    if ((p < base_addr) || ((p - base_addr) >= total_bytes)) 
        return NULL;

    idx = (size_t)((p - base_addr) / (uintptr_t)cfg->blk_size);
    return &cfg->ctrl[idx];
}
