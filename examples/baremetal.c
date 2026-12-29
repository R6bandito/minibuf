/* Single main loop. Edit MB_POOL_LIST in include/mb_pools_def.h to size the pools. */
#include "minibuf.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    const uint8_t sample[] = { 0x01, 0x00, 0xeb };  /* Sensor 1, 235 tenths of a degree */
    uint8_t out[sizeof(sample)];
    mb_desc_t *buf = NULL;
    mb_err_t err = MB_INIT_DEFAULT();  /* Once at startup, before enabling users. */
    if (err != MB_OK)
        return 1;

    err = mb_alloc(sizeof(sample), 4u, MB_ALLOC_NONE, &buf);
    if (err != MB_OK) {
        printf("Allocation failed (%d)\n", (int)err);
        return 1;  /* No buffer to free. A main loop could drop this sample. */
    }

    err = mb_copy_in(buf, 0u, sizeof(sample), sample);
    if (err != MB_OK || mb_copy_out(buf, 0u, sizeof(out), out) != sizeof(out)) {
        mb_free(buf);
        return 1;
    }
    mb_free(buf);  /* out[] belongs to us and survives the release. */

    if (memcmp(out, sample, sizeof(out)) != 0 || mb_check(NULL) != MB_OK ||
        mb_dump_leaks(NULL, NULL) != 0u)
        return 1;
    printf("Sensor %u: %u tenths of a degree\n", (unsigned)out[0],
           ((unsigned)out[1] << 8) | out[2]);
    return 0;
}
