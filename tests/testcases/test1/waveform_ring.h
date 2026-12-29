#ifndef WAVEFORM_RING_H
#define WAVEFORM_RING_H

#include <stdint.h>
#include <string.h>

#define WAVEFORM_NAME "/dm8168_waveform"
#define WAVEFORM_DEMO_NAME "/dm8168_waveform_demo"
#define WAVEFORM_FRAMES 1024u
#define WAVEFORM_RATE 44100u
#define WAVEFORM_SLOTS 64u
#define WAVEFORM_ABI 0x57415601u

typedef struct {
    uint32_t sequence;
    int16_t input[WAVEFORM_FRAMES];
    int16_t output[WAVEFORM_FRAMES * 2]; /* L0, R0, L1, R1, ... */
} WaveformBlock;

typedef struct {
    volatile uint32_t ready;
    volatile uint32_t head;
    volatile uint32_t tail;
    WaveformBlock blocks[WAVEFORM_SLOTS];
} WaveformRing;

/* The indices are aligned 32-bit words. Older EZSDK compilers use the same
 * full barrier as the existing audio rings. */
#if defined(__ATOMIC_ACQUIRE)
static inline uint32_t waveform_load(const volatile uint32_t *index)
{
    return __atomic_load_n(index, __ATOMIC_ACQUIRE);
}

static inline void waveform_store(volatile uint32_t *index, uint32_t value)
{
    __atomic_store_n(index, value, __ATOMIC_RELEASE);
}
#else
static inline uint32_t waveform_load(const volatile uint32_t *index)
{
    uint32_t value = *index;
    __sync_synchronize();
    return value;
}

static inline void waveform_store(volatile uint32_t *index, uint32_t value)
{
    __sync_synchronize();
    *index = value;
}
#endif

static inline int waveform_push(WaveformRing *ring, uint32_t sequence,
                                const void *input, const void *output)
{
    uint32_t head = waveform_load(&ring->head);
    WaveformBlock *slot;

    if (head - waveform_load(&ring->tail) >= WAVEFORM_SLOTS)
        return 0;
    slot = &ring->blocks[head % WAVEFORM_SLOTS];
    slot->sequence = sequence;
    memcpy(slot->input, input, sizeof(slot->input));
    memcpy(slot->output, output, sizeof(slot->output));
    waveform_store(&ring->head, head + 1);
    return 1;
}

static inline int waveform_pop(WaveformRing *ring, WaveformBlock *block)
{
    uint32_t tail = waveform_load(&ring->tail);

    if (tail == waveform_load(&ring->head))
        return 0;
    *block = ring->blocks[tail % WAVEFORM_SLOTS];
    waveform_store(&ring->tail, tail + 1);
    return 1;
}

#endif
