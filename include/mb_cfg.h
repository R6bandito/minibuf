#ifndef MB_CFG_H
#define MB_CFG_H

/*
 * MiniBuf 编译期配置（里程碑 1 默认值）
 * 后续进入目标 MCU 移植阶段，可根据 Q1~Q15 的结论调整。
 */

#ifndef MB_CHECK_LEVEL
/* 检查等级：0=发布版最小检查，1=廉价检查（默认推荐），2=完整调试 */
#define MB_CHECK_LEVEL 1
#endif

#ifndef MB_MAX_POOLS
/* 固定块池最大级数（1..8） */
#define MB_MAX_POOLS 8u
#endif

/* C99 静态断言宏（兼容 gcc -std=c99，不依赖 C11 _Static_assert） */
#define MB_STATIC_ASSERT(cond, name) \
    typedef char mb_static_assert_##name[(cond) ? 1 : -1]

#endif /* MB_CFG_H */
