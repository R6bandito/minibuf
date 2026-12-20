#ifndef MB_TYPES_H
#define MB_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 统一错误码定义（对应架构文档 7.1 节）
 */
typedef enum {
    MB_OK = 0,
    MB_E_INVAL,     /* 非法参数或野指针 */
    MB_E_NOMEM,     /* 数据块池耗尽（或触及保留水位） */
    MB_E_NODESC,    /* 描述符池耗尽 */
    MB_E_RANGE,     /* 长度/偏移越界 */
    MB_E_NOROOM,    /* Headroom / Tailroom 不足 */
    MB_E_SHARED,    /* 共享块只读，拒绝扩写或修改 */
    MB_E_RO,        /* 只读视图或只读存储 */
    MB_E_BUSY,      /* 设备正在占用（DEV_OWNED） */
    MB_E_STATE,     /* 非法状态（例如二次释放、释放非头段） */
    MB_E_CONTEXT,   /* 当前执行上下文不允许该操作 */
    MB_E_OVERFLOW   /* 16 位长度/偏移溢出 */
} mb_err_t;

/* 带外索引空闲链的链尾哨兵值 */
#define MB_FREE_END     ((uint16_t)0xFFFFu)

/* 数据块来源标识 src_id（0..N-1 为内置固定块池） */
#define MB_SRC_HEAP     ((uint8_t)0xFEu)
#define MB_SRC_EXT      ((uint8_t)0xFFu)

/* 数据块标志位 bflags（位于 mb_blk_hdr_t，对应架构文档 4.3 节） */
#define MB_BF_FREE      ((uint8_t)(1u << 0)) /* 块当前位于空闲链 */
#define MB_BF_RO        ((uint8_t)(1u << 1)) /* 底层存储只读（如 Flash） */
#define MB_BF_DMA       ((uint8_t)(1u << 2)) /* 设备 DMA 可访问 */
#define MB_BF_CACHED    ((uint8_t)(1u << 3)) /* 位于带 D-Cache 区域 */
#define MB_BF_DEV_OWNED ((uint8_t)(1u << 4)) /* DMA 正在写入，CPU 不可访问 */
#define MB_BF_EXT       ((uint8_t)(1u << 5)) /* 外部内存控制对象 */

/* 池属性 attr（位于 mb_pool_cfg_t） */
#define MB_POOL_ATTR_NORMAL ((uint8_t)0u)
#define MB_POOL_ATTR_DMA    ((uint8_t)(1u << 0))
#define MB_POOL_ATTR_CACHED ((uint8_t)(1u << 1))

/* 分配请求标志 alloc_flags（用于 mb_alloc / mb_pool_alloc_blk） */
#define MB_ALLOC_NONE          ((uint8_t)0u)
#define MB_ALLOC_DMA           ((uint8_t)(1u << 0)) /* 必须分配自 DMA 池 */
#define MB_ALLOC_PRIO_CRITICAL ((uint8_t)(1u << 1)) /* 允许突破保留水位 reserve */
#define MB_ALLOC_FALLBACK_UP   ((uint8_t)(1u << 2)) /* 当前规格池不可用时升级到更大规格池 */

/* 描述符标志位 flags（位于 mb_desc_t，对应架构文档 4.2 节） */
#define MB_DF_HEAD      ((uint8_t)(1u << 0)) /* 链头段标志，tot_len 仅在头段有效 */
#define MB_DF_VIEW_RO   ((uint8_t)(1u << 1)) /* 本视图强制只读 */
#define MB_DF_DEV       ((uint8_t)(1u << 2)) /* 描述符已交给设备（TX 映射期间） */

/* 描述符状态 state（非连续位模式，用于检测野指针和内存踩踏） */
#define MB_STATE_FREE   ((uint8_t)0x00u)
#define MB_STATE_OWNED  ((uint8_t)0x5Au)
#define MB_STATE_QUEUED ((uint8_t)0xC3u)
#define MB_STATE_DEV    ((uint8_t)0x96u)

/* 基础协议头长度（字节） */
#define MB_HDR_ETH          (14u)  /* 以太网头（不含 VLAN） */
#define MB_HDR_VLAN         (4u)   /* 802.1Q VLAN 标签 */
#define MB_HDR_IPV4         (20u)  /* IPv4 基本头（无选项） */
#define MB_HDR_IPV6         (40u)  /* IPv6 基本头 */
#define MB_HDR_UDP          (8u)   /* UDP 头 */
#define MB_HDR_TCP_NO_OPT   (20u)  /* TCP 基本头（无选项） */

/* 常用 Headroom 组合预留 */
#define MB_HEADROOM_ETH_IPV4_UDP        (MB_HDR_ETH + MB_HDR_IPV4 + MB_HDR_UDP)        /* 42 B */
#define MB_HEADROOM_ETH_IPV4_TCP_NO_OPT (MB_HDR_ETH + MB_HDR_IPV4 + MB_HDR_TCP_NO_OPT) /* 54 B */
#define MB_HEADROOM_ETH_IPV6_UDP        (MB_HDR_ETH + MB_HDR_IPV6 + MB_HDR_UDP)        /* 62 B */
#define MB_HEADROOM_ETH_IPV6_TCP_NO_OPT (MB_HDR_ETH + MB_HDR_IPV6 + MB_HDR_TCP_NO_OPT) /* 74 B */

#endif /* MB_TYPES_H */
