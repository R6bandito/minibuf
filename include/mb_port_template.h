#ifndef MB_PORT_H
#define MB_PORT_H

/*
 * MiniBuf Platform Port Template (L0).
 *
 * This file documents the complete port contract required by MiniBuf.
 * It is NOT compiled directly (named *_template.h so it never shadows
 * -Iports/<platform> include paths).
 *
 * How to use:
 *   - For supported platforms, you do NOT need this file — simply pass
 *     -Iports/baremetal, -Iports/freertos, -Iports/rtthread, or -Iports/host
 *     alongside -Iinclude.
 *   - For a custom MCU / RTOS (e.g. Zephyr, ThreadX, ESP-IDF, RISC-V):
 *       1. Copy this file to your project config directory as "mb_port.h"
 *          (or rename it to include/mb_port.h, noting that a local
 *          include/mb_port.h takes precedence over -Iports/* paths).
 *       2. Remove the #error directive below.
 *       3. Implement mb_crit_state_t, MB_CRIT_ENTER/EXIT, and MB_IN_ISR().
 *
 * Rules:
 *   - Critical sections MUST be nesting-safe and usable from BOTH task and ISR
 *     contexts (e.g. saved PRIMASK / BASEPRI / RTOS IRQ-disable level).
 *   - NEVER use an RTOS Mutex as MB_CRIT_ENTER/EXIT (cannot lock inside ISR).
 *   - Keep critical sections minimal: MiniBuf executes memcpy and user hooks
 *     (free_fn / svc_notify) strictly outside critical sections.
 */

#error "Copy mb_port_template.h to your project as mb_port.h, implement the macros below, and remove this line."

#include "mb_types.h"

/* 1. Saved interrupt-mask state type (e.g. uint32_t PRIMASK or UBaseType_t) */
typedef uint32_t mb_crit_state_t;

/* 2. Nesting-safe short critical section enter/exit (task & ISR safe) */
#define MB_CRIT_ENTER(state) \
    do {                     \
        (state) = 0u;        \
        /* TODO: disable IRQs / enter critical section and save prior state */ \
    } while (0)

#define MB_CRIT_EXIT(state)  \
    do {                     \
        (void)(state);       \
        /* TODO: restore saved IRQ state / exit critical section */ \
    } while (0)

/* 3. Returns non-zero when executing inside an interrupt / exception handler */
#define MB_IN_ISR() (0) /* TODO: e.g. (__get_IPSR() != 0u) */

/* 4. Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

/* 5. Optional hook invoked to wake the deferred-reclaim service task (spec section 4.6) */
typedef void (*mb_svc_notify_t)(uint32_t svc_flags);

#endif /* MB_PORT_H */
