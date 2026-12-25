#ifndef MB_TYPES_H
#define MB_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Unified error codes (see architecture spec section 7.1).
 */
typedef enum {
    MB_OK = 0,
    MB_E_INVAL,     /* Invalid argument or wild pointer */
    MB_E_NOMEM,     /* Data block pool exhausted (or reserve watermark hit) */
    MB_E_NODESC,    /* Descriptor pool exhausted */
    MB_E_RANGE,     /* Length or offset out of range */
    MB_E_NOROOM,    /* Insufficient headroom or tailroom */
    MB_E_SHARED,    /* Shared block is read-only; expansion/modification rejected */
    MB_E_RO,        /* Read-only view or read-only backing storage */
    MB_E_BUSY,      /* Owned by device (DEV_OWNED) */
    MB_E_STATE,     /* Invalid state (e.g. double-free, freeing non-HEAD segment) */
    MB_E_CONTEXT,   /* Operation not permitted in current execution context */
    MB_E_OVERFLOW   /* 16-bit length/offset or reference count overflow */
} mb_err_t;

/* Sentinel index marking the end of an out-of-band free list */
#define MB_FREE_END     ((uint16_t)0xFFFFu)

/* Block source IDs (0..N-1 identify built-in fixed-size block pools) */
#define MB_SRC_INVALID  ((uint8_t)0xFDu) /* Sentinel for missing/corrupted backing block */
#define MB_SRC_HEAP     ((uint8_t)0xFEu)
#define MB_SRC_EXT      ((uint8_t)0xFFu)

/* Data block flags stored in mb_blk_hdr_t.bflags (spec section 4.3) */
#define MB_BF_FREE      ((uint8_t)(1u << 0)) /* Block is currently on the free list */
#define MB_BF_RO        ((uint8_t)(1u << 1)) /* Backing storage is read-only (e.g. Flash) */
#define MB_BF_DMA       ((uint8_t)(1u << 2)) /* Accessible by DMA hardware */
#define MB_BF_CACHED    ((uint8_t)(1u << 3)) /* Resides in D-Cacheable memory */
#define MB_BF_DEV_OWNED       ((uint8_t)(1u << 4)) /* DMA write in progress; CPU access forbidden */
#define MB_BF_EXT             ((uint8_t)(1u << 5)) /* External memory control object */
#define MB_BF_FREE_ISR_SAFE   ((uint8_t)(1u << 6)) /* External free_fn may execute inside ISR */
#define MB_BF_RECLAIM_PENDING ((uint8_t)(1u << 7)) /* Queued on intrusive deferred reclaim list */

/* Service context notification bits (spec section 4.6) */
#define MB_SVC_RECLAIM_PENDING ((uint32_t)(1u << 0)) /* Deferred external blocks awaiting mb_service */
#define MB_SVC_LOW_MEM         ((uint32_t)(1u << 1)) /* Pool hit reserve/low-water threshold */

/* Callback invoked when the last reference to an external block drops to 0 */
typedef void (*mb_ext_free_fn_t)(void *base, uint16_t cap, void *arg);

/* Pool attributes stored in mb_pool_cfg_t.attr */
#define MB_POOL_ATTR_NORMAL ((uint8_t)0u)
#define MB_POOL_ATTR_DMA    ((uint8_t)(1u << 0))
#define MB_POOL_ATTR_CACHED ((uint8_t)(1u << 1))

/* Allocation flags passed to mb_alloc / mb_pool_alloc_blk */
#define MB_ALLOC_NONE          ((uint8_t)0u)
#define MB_ALLOC_DMA           ((uint8_t)(1u << 0)) /* Must allocate from a DMA-capable pool */
#define MB_ALLOC_PRIO_CRITICAL ((uint8_t)(1u << 1)) /* May consume reserved watermark blocks */
#define MB_ALLOC_FALLBACK_UP   ((uint8_t)(1u << 2)) /* Escalate to larger pool tiers if unavailable */
#define MB_ALLOC_ALLOW_CHAIN   ((uint8_t)(1u << 3)) /* Allow chained multi-segment allocation */

/* Descriptor flags stored in mb_desc_t.flags (spec section 4.2) */
#define MB_DF_HEAD      ((uint8_t)(1u << 0)) /* Chain head segment; tot_len is valid only here */
#define MB_DF_VIEW_RO   ((uint8_t)(1u << 1)) /* Force this descriptor view read-only */
#define MB_DF_DEV       ((uint8_t)(1u << 2)) /* Descriptor mapped to device (during TX DMA) */

/* Descriptor state magic values (non-contiguous to catch wild pointers/corruption) */
#define MB_STATE_FREE   ((uint8_t)0x00u)
#define MB_STATE_OWNED  ((uint8_t)0x5Au)
#define MB_STATE_QUEUED ((uint8_t)0xC3u)
#define MB_STATE_DEV    ((uint8_t)0x96u)

/* Base protocol header sizes (bytes) */
#define MB_HDR_ETH          (14u)  /* Ethernet header (without VLAN) */
#define MB_HDR_VLAN         (4u)   /* IEEE 802.1Q VLAN tag */
#define MB_HDR_IPV4         (20u)  /* IPv4 base header (no options) */
#define MB_HDR_IPV6         (40u)  /* IPv6 base header */
#define MB_HDR_UDP          (8u)   /* UDP header */
#define MB_HDR_TCP_NO_OPT   (20u)  /* TCP base header (no options) */

/* Common headroom reservation combinations (bytes) */
#define MB_HEADROOM_ETH_IPV4_UDP        (MB_HDR_ETH + MB_HDR_IPV4 + MB_HDR_UDP)        /* 42 B */
#define MB_HEADROOM_ETH_IPV4_TCP_NO_OPT (MB_HDR_ETH + MB_HDR_IPV4 + MB_HDR_TCP_NO_OPT) /* 54 B */
#define MB_HEADROOM_ETH_IPV6_UDP        (MB_HDR_ETH + MB_HDR_IPV6 + MB_HDR_UDP)        /* 62 B */
#define MB_HEADROOM_ETH_IPV6_TCP_NO_OPT (MB_HDR_ETH + MB_HDR_IPV6 + MB_HDR_TCP_NO_OPT) /* 74 B */

#endif /* MB_TYPES_H */
