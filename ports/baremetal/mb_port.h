#ifndef MB_PORT_H
#define MB_PORT_H

/*
 * MiniBuf Platform Port Template: Bare-Metal ARM Cortex-M (M0+/M3/M4/M7/M33).
 *
 * Usage:
 *   Copy this file over include/mb_port.h, or add -Iports/baremetal BEFORE -Iinclude
 *   (and remove/rename include/mb_port.h so the compiler picks this header).
 *
 * Requirements:
 *   - CMSIS core header matching your MCU (e.g. "stm32f4xx.h", "stm32h7xx.h", or "cmsis_compiler.h").
 *   - If building for a non-Cortex-M bare-metal MCU, replace __get_PRIMASK / __disable_irq /
 *     __set_PRIMASK / __get_IPSR with your architecture's equivalent intrinsics.
 */

#include "cmsis_compiler.h" /* Or include your vendor device header (e.g. "stm32h7xx.h") */
#include "mb_types.h"

/* Saved PRIMASK value (nesting-safe: restores previous IRQ state on exit) */
typedef uint32_t mb_crit_state_t;

/*
 * Enter a short critical section (protects ONLY mb_alloc / mb_free / mb_seg_dup_raw).
 * Safe in both main-loop and ISR contexts; preserves outer interrupt-disabled state.
 */
#define MB_CRIT_ENTER(state)           \
    do {                               \
        (state) = __get_PRIMASK();     \
        __disable_irq();               \
        __DMB();                       \
    } while (0)

#define MB_CRIT_EXIT(state)            \
    do {                               \
        __DMB();                       \
        __set_PRIMASK(state);          \
    } while (0)

/* Returns non-zero when executing inside any Cortex-M exception / ISR handler */
#define MB_IN_ISR() (__get_IPSR() != 0u)

/* Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

/* Optional hook invoked to wake the deferred-reclaim handler (spec section 4.6) */
typedef void (*mb_svc_notify_t)(uint32_t svc_flags);

/*
 * Optional integration snippet (main.c):
 *
 *   static volatile uint8_t g_mb_reclaim_flag = 0u;
 *
 *   static void mb_on_svc_notify(uint32_t svc_flags) {
 *       if ((svc_flags & MB_SVC_RECLAIM_PENDING) != 0u)
 *           g_mb_reclaim_flag = 1u;
 *   }
 *
 *   int main(void) {
 *       // ... clock, DMA, mb_init(&cfg with .svc_notify = mb_on_svc_notify) ...
 *       while (1) {
 *           if (g_mb_reclaim_flag != 0u) {
 *               g_mb_reclaim_flag = 0u;
 *               (void)mb_service(4u); // Bounded budget per loop iteration
 *           }
 *           // ... application logic ...
 *       }
 *   }
 *
 * Optional Cortex-M7 (D-Cache) DMA notes:
 *   - Before TX DMA start:  SCB_CleanDCache_by_Addr(aligned_addr, aligned_len);
 *   - After  RX DMA finish: SCB_InvalidateDCache_by_Addr(aligned_addr, aligned_len);
 *   - Always place Payload buffers in 32-byte-aligned DMA-accessible SRAM (NOT DTCM!).
 */

#endif /* MB_PORT_H */
