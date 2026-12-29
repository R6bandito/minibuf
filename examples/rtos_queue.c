/* Two host tasks. Only a descriptor pointer crosses the one-slot queue. */
#include "minibuf.h"
#include <pthread.h>
#include <stdio.h>

#ifndef MB_HOST_PTHREAD
#error "Build the example and all MiniBuf sources with -DMB_HOST_PTHREAD -pthread"
#endif

/* MiniBuf metadata lock. The queue below has its own synchronization. */
static pthread_mutex_t core_lock = PTHREAD_MUTEX_INITIALIZER;
void mb_host_crit_enter(void) { pthread_mutex_lock(&core_lock); }
void mb_host_crit_exit(void)  { pthread_mutex_unlock(&core_lock); }

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static mb_desc_t *slot;
static bool closed;

/* Producer task: 1 queued, 0 dropped, -1 allocation failure. */
static int send_sample(uint8_t value, bool wait) {
    mb_desc_t *pkt = NULL;
    if (mb_alloc(2u, 0u, MB_ALLOC_NONE, &pkt) != MB_OK)
        return -1;
    uint8_t *data = mb_data(pkt);
    data[0] = value;
    data[1] = (uint8_t)~value;

    pthread_mutex_lock(&lock);
    while (slot != NULL && wait)
        pthread_cond_wait(&changed, &lock);
    if (slot != NULL) {
        pthread_mutex_unlock(&lock);
        mb_free(pkt);  /* Full: sender still owns this packet. */
        return 0;
    }
    slot = pkt;  /* Ownership passes to the queue. Do not use pkt or data again. */
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    return 1;
}

static void *receive_task(void *arg) {
    unsigned *received = arg;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (slot == NULL && !closed)
            pthread_cond_wait(&changed, &lock);
        mb_desc_t *pkt = slot;
        slot = NULL;  /* The receiver now owns pkt, even after unlocking. */
        pthread_cond_signal(&changed);
        pthread_mutex_unlock(&lock);
        if (pkt == NULL)
            return NULL;  /* Closed and drained. */

        const uint8_t *p = mb_header_ptr(pkt, 0u, 2u, NULL);
        unsigned expected = *received == 0u ? 0u : *received + 1u;  /* 1 was dropped. */
        if (p != NULL && p[0] == expected && (p[0] ^ p[1]) == 0xff)
            (*received)++;
        mb_free(pkt);
    }
}

int main(void) {
    pthread_t receiver;
    unsigned sent = 1u, received = 0u;
    int result = 0;
    if (MB_INIT_DEFAULT() != MB_OK)
        return 1;

    /* Before starting the receiver, force both queue outcomes deterministically. */
    if (send_sample(0u, false) != 1 || send_sample(1u, false) != 0 ||
        pthread_create(&receiver, NULL, receive_task, &received) != 0) {
        mb_free(slot);  /* Drain the queue if no receiver was started. */
        return 1;
    }
    /* With a live receiver, wait for space instead of dropping. */
    for (unsigned i = 2u; i < 100u; i++) {
        result = send_sample((uint8_t)i, true);
        if (result < 0)
            break;
        sent += (unsigned)result;
    }
    pthread_mutex_lock(&lock);
    closed = true;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    if (pthread_join(receiver, NULL) != 0 || result < 0)
        return 1;
    printf("Queued %u, verified %u, dropped %u\n", sent, received, 100u - sent);
    return sent == 99u && received == sent && mb_check(NULL) == MB_OK &&
           mb_dump_leaks(NULL, NULL) == 0u ? 0 : 1;
}
