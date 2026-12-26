#ifndef MINIBUF_H
#define MINIBUF_H

/*
 * Umbrella header exposing the complete MiniBuf public API.
 *
 * Usage:
 *   #include "minibuf.h"
 *
 * Note:
 *   Select a platform port via your include path (e.g. -Iports/baremetal,
 *   -Iports/freertos, -Iports/rtthread, or -Iports/host for host PC tests).
 *   Link src/mb_easy.c only if you call mb_init_default() / MB_INIT_DEFAULT().
 */

#include "mb_types.h"
#include "mb_cfg.h"
#include "mb_port.h"
#include "mb_pool.h"
#include "mb_desc.h"
#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_share.h"
#include "mb_access.h"
#include "mb_ext.h"
#include "mb_diag.h"
#include "mb_easy.h"

#endif /* MINIBUF_H */
