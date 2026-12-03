/* Shared memory the HMI reads: plc-scan publishes its timing, plc-sim a
 * picture of the plant. One writer each, any number of readers.
 *
 * The writer never waits for a reader and makes no system call to publish:
 * plc-scan writes from its real-time loop. Readers copy under a sequence
 * lock and retry when the writer was in the middle of an update.
 *
 * This is a view for people, not a control path: the PLC's inputs and outputs
 * go only through /dev/plc/io.
 */
#ifndef QNXPLC_PLC_SHM_H
#define QNXPLC_PLC_SHM_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

/* "PLC3": changed with any layout below, so a reader built for another
 * layout ignores the memory instead of misreading it ("PLC1" had a float
 * plant clock, "PLC2" no C2 motor). */
#define PLC_SHM_MAGIC 0x504c4333u
#define PLC_SHM_SCAN  "/plc-scan"
#define PLC_SHM_SIM   "/plc-sim"

#define PLC_SHM_RING  4096          /* scan intervals kept: 41 s at 10 ms */
#define PLC_SHM_TOTES 16

typedef struct {
    uint32_t scans;
    int32_t  min_ns, max_ns;        /* deviation of an interval from the period */
    int32_t  mean_ns, sd_ns;
    uint32_t late, missed;
    uint32_t io_avg_ns, io_max_ns;  /* round trip of the I/O exchange */
} plc_jitter_summary_t;

typedef struct {
    uint32_t magic;                 /* PLC_SHM_MAGIC once initialised */
    uint32_t seq;                   /* sequence lock over the fields up to ring */
    int32_t  pid;
    uint32_t period_us;
    int32_t  priority;
    uint32_t report_s;
    uint32_t first_scan_ms;         /* CLOCK_MONOTONIC (time since boot) of this controller's first scan; 0 = none yet */
    plc_jitter_summary_t window;    /* the last report window */
    uint64_t scans;
    uint64_t head;                  /* intervals written; interval i is ring[i % PLC_SHM_RING] */
    int32_t  ring[PLC_SHM_RING];    /* deviation of each interval from the period, ns */
} plc_scan_shm_t;

typedef struct {
    uint32_t magic;
    uint32_t seq;
    int32_t  pid;
    double   t_s;                    /* plant clock: a float is coarser than a 10 ms step after 2 days */
    uint64_t steps;                  /* steps published: moves while plc-sim runs */
    float    belt_len_m, tote_len_m, pe_in_m, pe_out_m;
    float    speed_mps;
    int32_t  ntotes;
    float    tote_m[PLC_SHM_TOTES];  /* front edge of each tote on the belt */
    int32_t  queue;                  /* totes waiting at the infeed */
    uint32_t delivered;
    uint32_t motor_on, release_on, ds_ready;
    uint32_t jammed, motor_broken;   /* injected faults */
    uint32_t io_connected;
    float    speed2_mps;             /* C2 belt */
    uint32_t motor2_on, motor2_broken;
} plc_sim_shm_t;

/* Fault injection: signals to plc-sim, which toggle a fault each. The HMI
 * and plc-sim run as the same user, so no policy grants these. */
#define PLC_SIM_SIG_JAM    SIGUSR1       /* the lead tote sticks at the outfeed eye */
#define PLC_SIM_SIG_MOTOR  SIGUSR2       /* M1 does not turn */
#define PLC_SIM_SIG_MOTOR2 (SIGRTMIN)    /* M2 does not turn */

/* Writer side of the sequence lock. */
static inline void plc_shm_write_begin(uint32_t *seq)
{
    __atomic_store_n(seq, __atomic_load_n(seq, __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

static inline void plc_shm_write_end(uint32_t *seq)
{
    __atomic_store_n(seq, __atomic_load_n(seq, __ATOMIC_RELAXED) + 1, __ATOMIC_RELEASE);
}

/* Copy len bytes of a published struct (from its start) consistently.
 * Returns 0, or -1 if the writer kept it busy (or died mid-update). */
int plc_shm_read(const void *shm, const uint32_t *seq, void *dst, size_t len);

/* Append one interval to the ring (writer). */
void plc_shm_ring_push(plc_scan_shm_t *s, int32_t dev_ns);

/* Copy the intervals from index *since on, at most max of them (the newest
 * if more are there). Intervals already overwritten are skipped. Returns the
 * number copied and sets *since past the last one; if the writer started
 * over (head < *since), starts again from 0. */
size_t plc_shm_ring_read(const plc_scan_shm_t *s, uint64_t *since, int32_t *dst, size_t max);

/* Is the plc-sim that published a (read earlier) still stepping in b?
 * The same pid, and a step published in between. */
int plc_sim_moved(const plc_sim_shm_t *a, const plc_sim_shm_t *b);

/* Map a shared memory object of size bytes. writer: create it if needed.
 * Returns NULL if it does not exist (reader) or on error. */
void *plc_shm_map(const char *name, size_t size, int writer);

#endif
