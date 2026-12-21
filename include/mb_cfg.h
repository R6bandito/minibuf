#ifndef MB_CFG_H
#define MB_CFG_H

/*
 * MiniBuf compile-time configuration (Milestone 1 defaults).
 * Values may be tuned during MCU porting once design questions Q1-Q15 are finalized.
 */

#ifndef MB_CHECK_LEVEL
/* Check level: 0 = minimal release checks, 1 = cheap checks (default), 2 = full debug */
#define MB_CHECK_LEVEL 1
#endif

#ifndef MB_MAX_POOLS
/* Maximum number of fixed-size block pool tiers (1..8) */
#define MB_MAX_POOLS 8u
#endif

/* C99 compile-time assertion macro (does not rely on C11 _Static_assert) */
#define MB_STATIC_ASSERT(cond, name) \
    typedef char mb_static_assert_##name[(cond) ? 1 : -1]

#endif /* MB_CFG_H */
