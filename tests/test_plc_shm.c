/* Host unit tests for the shared memory the HMI reads. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "check.h"
#include "plc_shm.h"

static plc_scan_shm_t *new_scan(void)
{
    plc_scan_shm_t *s = calloc(1, sizeof *s);
    s->magic = PLC_SHM_MAGIC;
    return s;
}

static void test_ring_reads_what_was_pushed(void)
{
    plc_scan_shm_t *s = new_scan();
    int32_t out[16];
    uint64_t since = 0;
    CHECK(plc_shm_ring_read(s, &since, out, 16) == 0);

    for (int i = 0; i < 5; i++) {
        plc_shm_ring_push(s, i * 100);
    }
    CHECK(plc_shm_ring_read(s, &since, out, 16) == 5);
    CHECK(out[0] == 0 && out[4] == 400);
    CHECK(since == 5);

    plc_shm_ring_push(s, -7);
    CHECK(plc_shm_ring_read(s, &since, out, 16) == 1);
    CHECK(out[0] == -7);
    CHECK(plc_shm_ring_read(s, &since, out, 16) == 0);
    free(s);
}

static void test_ring_gives_the_newest_when_limited(void)
{
    plc_scan_shm_t *s = new_scan();
    for (int i = 0; i < 100; i++) {
        plc_shm_ring_push(s, i);
    }
    int32_t out[10];
    uint64_t since = 0;
    CHECK(plc_shm_ring_read(s, &since, out, 10) == 10);
    CHECK(out[0] == 90 && out[9] == 99);
    CHECK(since == 100);
    free(s);
}

static void test_ring_skips_overwritten(void)
{
    plc_scan_shm_t *s = new_scan();
    int n = PLC_SHM_RING * 3 + 17;
    for (int i = 0; i < n; i++) {
        plc_shm_ring_push(s, i);
    }
    int32_t *out = malloc(PLC_SHM_RING * sizeof *out);
    uint64_t since = 0;
    size_t got = plc_shm_ring_read(s, &since, out, PLC_SHM_RING);
    CHECK(got == PLC_SHM_RING - 1);
    CHECK(out[got - 1] == n - 1);
    CHECK(out[0] == n - (int)got);
    CHECK(since == (uint64_t)n);
    free(out);
    free(s);
}

static void test_ring_restarts_when_writer_did(void)
{
    plc_scan_shm_t *s = new_scan();
    int32_t out[8];
    uint64_t since = 500;            /* from an earlier writer */
    plc_shm_ring_push(s, 11);
    plc_shm_ring_push(s, 22);
    CHECK(plc_shm_ring_read(s, &since, out, 8) == 2);
    CHECK(out[0] == 11);
    CHECK(since == 2);
    free(s);
}

static void test_seqlock_read(void)
{
    plc_sim_shm_t w;
    memset(&w, 0, sizeof w);
    w.magic = PLC_SHM_MAGIC;
    plc_shm_write_begin(&w.seq);
    w.delivered = 42;
    w.ntotes = 3;
    CHECK(w.seq % 2 == 1);
    plc_sim_shm_t r;
    CHECK(plc_shm_read(&w, &w.seq, &r, sizeof r) == -1);   /* mid-update */
    plc_shm_write_end(&w.seq);
    CHECK(w.seq == 2);
    CHECK(plc_shm_read(&w, &w.seq, &r, sizeof r) == 0);
    CHECK(r.delivered == 42 && r.ntotes == 3);
}

static void test_map_writer_then_reader(void)
{
    char name[64];
    snprintf(name, sizeof name, "/qnxplc-test-%d", (int)getpid());
    CHECK(plc_shm_map(name, sizeof(plc_sim_shm_t), 0) == NULL);   /* not there yet */

    plc_sim_shm_t *w = plc_shm_map(name, sizeof *w, 1);
    CHECK(w != NULL);
    if (w != NULL) {
        w->delivered = 7;
        const plc_sim_shm_t *r = plc_shm_map(name, sizeof *r, 0);
        CHECK(r != NULL);
        CHECK(r != NULL && r->delivered == 7);
        /* A reader expecting more than is there gets nothing. */
        CHECK(plc_shm_map(name, sizeof *w + 4096, 0) == NULL);
    }
    shm_unlink(name);
}

int main(void)
{
    test_ring_reads_what_was_pushed();
    test_ring_gives_the_newest_when_limited();
    test_ring_skips_overwritten();
    test_ring_restarts_when_writer_did();
    test_seqlock_read();
    test_map_writer_then_reader();
    return check_summary("plc_shm");
}
