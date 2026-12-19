#ifndef MB_PORT_H
#define MB_PORT_H

#include "mb_types.h"

/*
 * 端口抽象层（L0）
 * 里程碑 1 在 PC 单线程环境下使用空临界区桩函数；
 * 里程碑 3 再替换为 pthread mutex / 目标 MCU 的 PRIMASK / BASEPRI。
 */

typedef uint32_t mb_crit_state_t;

#define MB_CRIT_ENTER(state) do { (state) = 0u; (void)(state); } while (0)
#define MB_CRIT_EXIT(state)  do { (void)(state); } while (0)
#define MB_IN_ISR()          (0)

/* 统一错误钩子类型（对应架构文档 5.9 节） */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

#endif /* MB_PORT_H */
