#ifndef MB_CFG_H
#define MB_CFG_H

/*
 * MiniBuf compile-time configuration defaults.
 * Override any macro via compiler flags (-D...) or a pre-included config header.
 */

#ifndef MB_CHECK_LEVEL
/* Check level: 0 = minimal release checks, 1 = cheap checks (default), 2 = full debug */
#define MB_CHECK_LEVEL 1
#endif

#ifndef MB_MAX_POOLS
/* Maximum number of fixed-size block pool tiers (1..8) */
#define MB_MAX_POOLS 8u
#endif

#ifndef MB_DMA_CACHE_LINE
/*
 * Cache-line alignment (bytes, 0 or power of 2) enforced on MB_POOL_ATTR_DMA pools
 * during mb_pool_init() and mb_check(). Set to 32u (e.g. Cortex-M7) or 64u on cached
 * DMA targets so adjacent DMA blocks never share a cache line; keep 0u on uncached
 * MCUs or host PC unit tests.
 */
#define MB_DMA_CACHE_LINE 0u
#endif

/* C99 compile-time assertion macro (does not rely on C11 _Static_assert) */
#define MB_STATIC_ASSERT(cond, name) \
    typedef char mb_static_assert_##name[(cond) ? 1 : -1]

#endif /* MB_CFG_H */
