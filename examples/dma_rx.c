/* Host simulation. All MiniBuf calls and slot returns run in one task. */
#include "minibuf.h"
#include <stdio.h>

typedef struct {
    uint8_t bytes[32];
    bool busy;
    unsigned returns;
} rx_slot_t;

static rx_slot_t ring[2];

static void recycle(void *base, uint16_t cap, void *arg) {
    rx_slot_t *slot = arg;
    (void)base;
    (void)cap;
    slot->returns++;
    slot->busy = false;  /* A real driver could now queue this slot for rearming. */
}

static int receive_one(rx_slot_t *slot, uint8_t seq) {
    mb_desc_t *frame = NULL, *body = NULL;
    unsigned before = slot->returns;
    if (slot->busy)
        return 1;
    slot->busy = true;
    slot->bytes[0] = 2u;  /* Simulated RX: length followed by two payload bytes. */
    slot->bytes[1] = seq;
    slot->bytes[2] = 0x55u;

    /* Only after RX completion, device handoff and any required cache maintenance. */
    if (mb_attach_ext(slot->bytes, sizeof(slot->bytes), 0u, 3u, MB_BF_DMA | MB_BF_RO,
                      recycle, slot, &frame) != MB_OK) {
        slot->busy = false;  /* Attach failed: the driver still owns the slot. */
        return 1;
    }
    const uint8_t *length = mb_header_ptr(frame, 0u, 1u, NULL);
    if (length == NULL || mb_slice(frame, 1u, *length, MB_DF_VIEW_RO, &body) != MB_OK) {
        mb_free(frame);
        return 1;
    }
    mb_free(frame);  /* The slice keeps the slot alive. Stop using length. */

    const uint8_t *p = mb_header_ptr(body, 0u, 2u, NULL);
    bool ok = slot->busy && slot->returns == before && p == slot->bytes + 1 &&
              p[0] == seq && p[1] == 0x55u;
    mb_free(body);  /* Last reference: recycle runs here in task context. */
    return ok && !slot->busy && slot->returns == before + 1u ? 0 : 1;
}

int main(void) {
    if (MB_INIT_DEFAULT() != MB_OK)
        return 1;
    for (unsigned i = 0u; i < 4u; i++)
        if (receive_one(&ring[i % 2u], (uint8_t)i) != 0)
            return 1;
    printf("RX slot returns: %u, %u\n", ring[0].returns, ring[1].returns);
    return mb_check(NULL) == MB_OK && mb_dump_leaks(NULL, NULL) == 0u ? 0 : 1;
}
