#ifndef BLOCK_RING_H
#define BLOCK_RING_H

#include <stdint.h>

/* 与原项目一致：head/tail 无锁块环，槽位数等于块数（20，非 2 的幂，用取模） */
#define BLOCK_COUNT        20
#define RING_SLOTS         BLOCK_COUNT
#define POLL_SPIN_LIMIT    8u
#define HOST_POLL_SLEEP_US 50u

typedef struct {
    volatile uint32_t head;
    volatile uint32_t tail;
} block_ring_t;

#define MEM_BARRIER() __sync_synchronize()

static inline void block_ring_init(block_ring_t *ring) {
    ring->head = 0;
    ring->tail = 0;
}

static inline uint32_t block_ring_count(block_ring_t *ring) {
    return ring->head - ring->tail;
}

static inline int block_ring_empty(block_ring_t *ring) {
    return ring->head == ring->tail;
}

static inline int block_ring_full(block_ring_t *ring) {
    return block_ring_count(ring) >= BLOCK_COUNT;
}

static inline uint32_t block_ring_write_slot(block_ring_t *ring) {
    return ring->head % RING_SLOTS;
}

static inline uint32_t block_ring_read_slot(block_ring_t *ring) {
    return ring->tail % RING_SLOTS;
}

static inline void block_ring_publish(block_ring_t *ring) {
    MEM_BARRIER();
    ring->head++;
}

static inline void block_ring_release(block_ring_t *ring) {
    MEM_BARRIER();
    ring->tail++;
}

#endif /* BLOCK_RING_H */
