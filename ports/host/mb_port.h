#ifndef MB_PORT_H
#define MB_PORT_H

#include "mb_types.h"

/*
 * Host PC platform port stub (L0) for unit, differential, and pthread stress tests.
 * Defaults to single-threaded no-op critical sections; opt in with:
 *   -DMB_HOST_PTHREAD  for POSIX mutex critical sections
 *   -DMB_HOST_SIM_ISR  for simulated ISR context switching
 *
 * For real MCUs, point your include path (-I) to ports/baremetal, ports/freertos,
 * or ports/rtthread instead of ports/host.
 */

typedef uint32_t mb_crit_state_t;

#ifdef MB_HOST_PTHREAD
extern void mb_host_crit_enter(void);
extern void mb_host_crit_exit(void);
#define MB_CRIT_ENTER(state) do { (state) = 0u; (void)(state); mb_host_crit_enter(); } while (0)
#define MB_CRIT_EXIT(state)  do { (void)(state); mb_host_crit_exit(); } while (0)
#else
#define MB_CRIT_ENTER(state) do { (state) = 0u; (void)(state); } while (0)
#define MB_CRIT_EXIT(state)  do { (void)(state); } while (0)
#endif
#ifdef MB_HOST_SIM_ISR
extern int mb_host_in_isr(void);
#define MB_IN_ISR()          (mb_host_in_isr())
#else
#define MB_IN_ISR()          (0)
#endif

/* Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

/* Optional hook invoked to wake the deferred-reclaim service task (spec section 4.6) */
typedef void (*mb_svc_notify_t)(uint32_t svc_flags);

#endif /* MB_PORT_H */
