#ifndef MB_PORT_H
#define MB_PORT_H

#include "mb_types.h"

/*
 * Platform port abstraction layer (L0).
 * Milestone 1 uses no-op single-threaded critical section stubs on host PC;
 * Milestone 3 replaces them with pthread mutexes or MCU PRIMASK/BASEPRI.
 */

typedef uint32_t mb_crit_state_t;

#define MB_CRIT_ENTER(state) do { (state) = 0u; (void)(state); } while (0)
#define MB_CRIT_EXIT(state)  do { (void)(state); } while (0)
#define MB_IN_ISR()          (0)

/* Unified error hook callback type (spec section 5.9) */
typedef void (*mb_error_hook_t)(mb_err_t code, const void *obj, const char *site);

#endif /* MB_PORT_H */
