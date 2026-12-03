#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "plc_shm.h"

#define READ_TRIES 1000

int plc_shm_read(const void *shm, const uint32_t *seq, void *dst, size_t len)
{
    for (int i = 0; i < READ_TRIES; i++) {
        uint32_t s1 = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
        if (s1 & 1) {
            continue;
        }
        memcpy(dst, shm, len);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(seq, __ATOMIC_RELAXED) == s1) {
            return 0;
        }
    }
    return -1;
}

void plc_shm_ring_push(plc_scan_shm_t *s, int32_t dev_ns)
{
    uint64_t h = __atomic_load_n(&s->head, __ATOMIC_RELAXED);
    s->ring[h % PLC_SHM_RING] = dev_ns;
    __atomic_store_n(&s->head, h + 1, __ATOMIC_RELEASE);
}

size_t plc_shm_ring_read(const plc_scan_shm_t *s, uint64_t *since, int32_t *dst, size_t max)
{
    uint64_t head = __atomic_load_n(&s->head, __ATOMIC_ACQUIRE);
    if (*since > head) {
        *since = 0;   /* the writer started over */
    }
    uint64_t from = *since;
    if (head - from > max) {
        from = head - max;
    }
    if (head - from > PLC_SHM_RING - 1) {
        from = head - (PLC_SHM_RING - 1);
    }
    for (uint64_t i = from; i < head; i++) {
        dst[i - from] = s->ring[i % PLC_SHM_RING];
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    /* While copying, the writer may have gone on and overwritten the oldest
     * ones: interval h overwrites h - RING. Drop any that may be new data. */
    uint64_t head2 = __atomic_load_n(&s->head, __ATOMIC_RELAXED);
    uint64_t valid = head2 >= PLC_SHM_RING - 1 ? head2 - (PLC_SHM_RING - 1) : 0;
    size_t n = (size_t)(head - from);
    size_t skip = 0;
    if (valid > from) {
        skip = (size_t)(valid - from) < n ? (size_t)(valid - from) : n;
        memmove(dst, dst + skip, (n - skip) * sizeof *dst);
    }
    *since = head;
    return n - skip;
}

int plc_sim_moved(const plc_sim_shm_t *a, const plc_sim_shm_t *b)
{
    return a->pid == b->pid && a->steps != b->steps;
}

void *plc_shm_map(const char *name, size_t size, int writer)
{
    int fd = shm_open(name, writer ? O_RDWR | O_CREAT : O_RDONLY, 0644);
    if (fd == -1) {
        return NULL;
    }
    if (writer && ftruncate(fd, (off_t)size) == -1) {
        close(fd);
        return NULL;
    }
    struct stat st;
    if (!writer && (fstat(fd, &st) == -1 || (size_t)st.st_size < size)) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, size, writer ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}
