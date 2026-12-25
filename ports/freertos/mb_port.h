#ifndef MB_PORT_H
#define MB_PORT_H

/*
 * MiniBuf Platform Port Template: FreeRTOS (ARM Cortex-M0+/M3/M4/M7/M33).
 *
 * Usage:
 *   Copy this file over include/mb_port.h (or configure include search paths so this
 *   header shadows the default host stub).
 *
 * IMPORTANT FreeRTOS ISR priority rule:
 *   - NEVER use a FreeRTOS Mutex inside MB_CRIT_ENTER/EXIT (Mutexes cannot be used in ISR).
 *   - Any peripheral ISR calling mb_free() / mb_attach_ext() / mb_alloc() MUST have a
 *     numeric interrupt priority >= configMAX_SYSCALL_INTERRUPT_PRIORITY (i.e. logically
 *     lower or equal urgency than FreeRTOS's BASEPRI syscall mask).
 *   - On Cortex-M0/M0+ (no BASEPRI), FreeRTOS implements these macros using PRIMASK safely.
 */

#include "FreeRTOS.h"
#include "task.h"
#include "mb_types.h"

/* Saved interrupt mask returned by taskENTER_CRITICAL_FROM_ISR() */
typedef UBaseType_t mb_crit_state_t;

/*
 * Returns non-zero when executing inside an exception / ISR handler.
 * Uses xPortIsInsideInterrupt() if provided by your port; otherwise falls back to IPSR.
 */
#ifdef xPortIsInsideInterrupt
#define MB_IN_ISR() (xPortIsInsideInterrupt() != pdFALSE)
#else
#include "cmsis_compiler.h"
#define MB_IN_ISR() (__get_IPSR() != 0u)
#endif

/*
 * Unified Task + ISR safe critical section.
 * Protects ONLY the 3 micro-critical sections inside mb_buf.c (mb_alloc / mb_free / mb_seg_dup_raw).
 */
#define MB_CRIT_ENTER(state)                              \
    do {                                                  \
        if (MB_IN_ISR()) {                                \
            (state) = taskENTER_CRITICAL_FROM_ISR();      \
        } else {                                          \
            (state) = 0u;                                 \
            taskENTER_CRITICAL();                         \
        }                                                 \
    } while (0)

#define MB_CRIT_EXIT(state)                               \
    do {                                                  \
        if (MB_IN_ISR()) {                                \
            taskEXIT_CRITICAL_FROM_ISR(state);            \
        } else {                                          \
            (void)(state);                                \
            taskEXIT_CRITICAL();                          \
        }                                                 \
    } while (0)

/* Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

/* Optional hook invoked to wake the deferred-reclaim service task (spec section 4.6) */
typedef void (*mb_svc_notify_t)(uint32_t svc_flags);

/*
 * Optional drop-in service task integration snippet (app_mb.c):
 *
 *   #include "mb_ext.h"
 *   #define MB_SVC_BUDGET 8u
 *
 *   static TaskHandle_t g_mb_svc_task = NULL;
 *
 *   static void mb_svc_notify(uint32_t svc_flags) {
 *       if (((svc_flags & MB_SVC_RECLAIM_PENDING) == 0u) || (g_mb_svc_task == NULL))
 *           return;
 *       if (MB_IN_ISR()) {
 *           BaseType_t woken = pdFALSE;
 *           vTaskNotifyGiveFromISR(g_mb_svc_task, &woken);
 *           portYIELD_FROM_ISR(woken);
 *       } else {
 *           xTaskNotifyGive(g_mb_svc_task);
 *       }
 *   }
 *
 *   static void mb_svc_task_entry(void *arg) {
 *       (void)arg;
 *       for (;;) {
 *           ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
 *           while (mb_service(MB_SVC_BUDGET) == MB_SVC_BUDGET) {
 *               taskYIELD(); // Keep low-priority task responsive under burst traffic
 *           }
 *       }
 *   }
 *
 *   // During init: create task FIRST so g_mb_svc_task is valid, then pass .svc_notify = mb_svc_notify.
 */

#endif /* MB_PORT_H */
