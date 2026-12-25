#include <stdio.h>
#include <string.h>

#include "mb_diag.h"
#include "mb_easy.h"
#include "mb_ext.h"

/*
 * Demo & smoke test for the X-Macro one-line startup wrapper (mb_easy.h / mb_easy.c).
 * All printf output is strictly ASCII.
 */

static int g_pass = 0;
static int g_fail = 0;

static void record_check(int cond, const char *expr, const char *file, int line) {
    if (cond)
        g_pass++;
    else {
        g_fail++;
        printf("  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) record_check((cond) ? 1 : 0, #cond, __FILE__, __LINE__)

int main(void) {
    static const uint8_t rom_msg[] = "HELLO_XMACRO";
    mb_desc_t *pkt = NULL;
    mb_desc_t *ext = NULL;
    mb_stats_t st;
    mb_check_report_t rep;
    uint8_t *hdr = NULL;

    printf("MiniBuf X-Macro One-Line Startup Demo (mb_easy)\n");
    printf("===============================================\n");

    /* One-line initialization generated entirely from include/mb_pools_def.h */
    CHECK(MB_INIT_DEFAULT() == MB_OK);

    CHECK(mb_stats(&st) == MB_OK);
    CHECK(st.npools == (uint8_t)MB_CFG_NPOOLS);
    CHECK(st.desc_count == (uint16_t)MB_CFG_DESC_COUNT);
    CHECK(st.ext_count == (uint16_t)MB_CFG_EXT_COUNT);

    /* Allocate small packet with 42B headroom and push header */
    CHECK(mb_alloc(16u, MB_HEADROOM_ETH_IPV4_UDP, MB_ALLOC_NONE, &pkt) == MB_OK);
    CHECK(mb_blk_cap(pkt->blk) == 64u); /* Fits Pool 0 (64B) */
    CHECK(mb_push(pkt, MB_HDR_ETH, &hdr) == MB_OK);
    memset(hdr, 0xAA, MB_HDR_ETH);
    CHECK(mb_tot_len(pkt) == 30u);

    /* Attach Flash ROM constant via default ext pool */
    CHECK(mb_attach_ext((void *)rom_msg, (uint16_t)(sizeof(rom_msg) - 1u), 0u,
                        (uint16_t)(sizeof(rom_msg) - 1u), MB_BF_RO, NULL, NULL, &ext) == MB_OK);
    CHECK(mb_is_writable(ext) == false);

    mb_free(ext);
    mb_free(pkt);

    CHECK(mb_check(&rep) == MB_OK);
    CHECK(mb_dump_leaks(NULL, NULL) == 0u);

    printf("  Pools: %u | Desc: %u/%u | Ext: %u/%u | Leaks: 0\n",
           (unsigned)st.npools,
           (unsigned)st.desc_free_cnt, (unsigned)st.desc_count,
           (unsigned)st.ext_free_cnt,  (unsigned)st.ext_count);
    printf("-----------------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
