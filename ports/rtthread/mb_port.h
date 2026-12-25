#ifndef MB_PORT_H
#define MB_PORT_H

/*
 * MiniBuf Platform Port Template: RT-Thread (3.x / 4.x / 5.x, Nano & Standard).
 *
 * Usage:
 *   Copy this file over include/mb_port.h (or configure SConscript / CMakeLists include
 *   paths so this header shadows the default host stub).
 *
 * Portability note:
 *   rt_hw_interrupt_disable() / rt_hw_interrupt_enable() work identically across
 *   ARM Cortex-M, RISC-V, and other RT-Thread architectures, and are safe inside
 *   both thread and ISR contexts (nesting-safe via saved interrupt level).
 */

#include <rthw.h>
#include <rtthread.h>
#include "mb_types.h"

/* Saved CPU interrupt level returned by rt_hw_interrupt_disable() */
typedef rt_base_t mb_crit_state_t;

/*
 * Enter/exit a short critical section (protects ONLY mb_alloc / mb_free / mb_seg_dup_raw).
 * Safe in both thread and ISR contexts; preserves prior interrupt mask on exit.
 */
#define MB_CRIT_ENTER(state)                        \
    do {                                            \
        (state) = rt_hw_interrupt_disable();        \
    } while (0)

#define MB_CRIT_EXIT(state)                         \
    do {                                            \
        rt_hw_interrupt_enable(state);              \
    } while (0)

/* Returns non-zero when executing inside any RT-Thread managed ISR */
#define MB_IN_ISR() (rt_interrupt_get_nest() != 0u)

/* Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

/* Optional hook invoked to wake the deferred-reclaim service thread (spec section 4.6) */
typedef void (*mb_svc_notify_t)(uint32_t svc_flags);

/*
 * Optional drop-in service thread integration snippet (app_mb.c):
 *
 *   #include "mb_ext.h"
 *   #define MB_SVC_BUDGET 8u
 *
 *   static struct rt_semaphore g_mb_svc_sem;
 *
 *   static void mb_svc_notify(uint32_t svc_flags) {
 *       if ((svc_flags & MB_SVC_RECLAIM_PENDING) != 0u)
 *           rt_sem_release(&g_mb_svc_sem); // Safe in both thread and ISR on RT-Thread
 *   }
 *
 *   static void mb_svc_thread_entry(void *param) {
 *       (void)param;
 *       for (;;) {
 *           if (rt_sem_take(&g_mb_svc_sem, RT_WAITING_FOREVER) == RT_EOK) {
 *               while (mb_service(MB_SVC_BUDGET) == MB_SVC_BUDGET) {
 *                   rt_thread_yield(); // Avoid starving peer threads on burst reclaim
 *               }
 *           }
 *       }
 *   }
 *
 *   // During init:
 *   //   rt_sem_init(&g_mb_svc_sem, "mbsvc", 0, RT_IPC_FLAG_PRIO);
 *   //   rt_thread_startup(svc_thread);
 *   //   pass .svc_notify = mb_svc_notify in mb_init_cfg_t.
 */

#endif /* MB_PORT_H */
