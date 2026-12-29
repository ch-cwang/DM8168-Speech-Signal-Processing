#include "waveform_shm.h"
#include "waveform_udp.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

static void check_ring(void)
{
    WaveformRing *ring = calloc(1, sizeof(*ring));
    WaveformBlock block;
    int16_t input[WAVEFORM_FRAMES];
    int16_t output[WAVEFORM_FRAMES * 2];
    uint32_t i;

    assert(ring != NULL);
    ring->head = UINT32_MAX - 2;
    ring->tail = UINT32_MAX - 2;
    for (i = 0; i < WAVEFORM_FRAMES; ++i) {
        input[i] = (int16_t)i;
        output[2 * i] = (int16_t)(i + 42);
        output[2 * i + 1] = (int16_t)(-(int)i - 17);
    }
    assert(!waveform_pop(ring, &block));
    for (i = 0; i < WAVEFORM_SLOTS; ++i) {
        input[0] = (int16_t)i;
        assert(waveform_push(ring, i, input, output));
    }
    assert(!waveform_push(ring, 999, input, output));
    for (i = 0; i < WAVEFORM_SLOTS; ++i) {
        assert(waveform_pop(ring, &block));
        assert(block.sequence == i && block.input[0] == (int16_t)i);
        assert(memcmp(&block.input[1], &input[1], sizeof(input) - sizeof(input[0])) == 0);
        assert(memcmp(block.output, output, sizeof(output)) == 0);
    }
    assert(!waveform_pop(ring, &block));
    assert(waveform_push(ring, 1000, input, output));
    assert(waveform_pop(ring, &block) && block.sequence == 1000);
    free(ring);
    puts("PASS: frame pairing, full-ring drop, slot reuse and index wrap");
}

static void check_udp_packet(void)
{
    int16_t input[WAVEFORM_FRAMES] = { 123, -32768, 32767 };
    int16_t output[WAVEFORM_FRAMES * 2] = { 9, -10, 234, -345 };
    WaveformEnvelope source;
    WaveformEnvelope decoded;
    uint8_t packet[WAVEFORM_PACKET_BYTES];

    output[2 * WAVEFORM_FRAMES - 1] = 252;
    waveform_envelope(&source, 0x12345678u, input, output);
    waveform_encode(&source, packet);
    assert(packet[4] == 0x78 && packet[7] == 0x12);
    assert(waveform_decode(&decoded, packet, sizeof(packet)));
    assert(decoded.sequence == 0x12345678u);
    assert(decoded.peaks[0][0].low == -32768 && decoded.peaks[0][0].high == 32767);
    assert(decoded.peaks[1][0].low == 0 && decoded.peaks[1][0].high == 234);
    assert(decoded.peaks[2][0].low == -345 && decoded.peaks[2][0].high == 0);
    assert(decoded.peaks[2][WAVEFORM_BUCKETS - 1].high == 252);
    assert(!waveform_decode(&decoded, packet, sizeof(packet) - 1));
    packet[0] ^= 1;
    assert(!waveform_decode(&decoded, packet, sizeof(packet)));
    puts("PASS: UDP packet framing, signed peaks and channel order");
}

#ifndef _WIN32
static void check_shared_memory(void)
{
    char name[48];
    char lock_name[64];
    WaveformWriter writer = { -1, NULL };
    WaveformWriter other_writer = { -1, NULL };
    WaveformReader reader = { -1, NULL };
    WaveformReader other_reader = { -1, NULL };
    WaveformBlock block;
    int16_t input[WAVEFORM_FRAMES] = { 123 };
    int16_t output[WAVEFORM_FRAMES * 2] = { 234, -345 };
    unsigned int i;

    snprintf(name, sizeof(name), "/dm8168_waveform_check_%ld", (long)getpid());
    assert(waveform_poll_reader(&reader, name) == 0);
    assert(waveform_open_writer(&writer, name));
    assert(!waveform_open_writer(&other_writer, name));
    assert(waveform_poll_reader(&reader, name) == 1);
    assert(waveform_poll_reader(&other_reader, name) == 0);
    assert(waveform_poll_reader(&reader, name) == 2);
    assert(waveform_push(writer.ring, 1, input, output));
    assert(waveform_pop(reader.ring, &block));
    assert(block.sequence == 1 && block.input[0] == 123 &&
           block.output[0] == 234 && block.output[1] == -345);
    waveform_close_reader(&reader);
    for (i = 0; i < WAVEFORM_SLOTS; ++i)
        assert(waveform_push(writer.ring, i + 2, input, output));
    assert(!waveform_push(writer.ring, 100, input, output));
    assert(waveform_poll_reader(&reader, name) == 1);
    assert(!waveform_pop(reader.ring, &block));
    assert(waveform_push(writer.ring, 101, input, output));
    assert(waveform_pop(reader.ring, &block) && block.sequence == 101);
    waveform_close_writer(&writer, name);
    assert(waveform_open_writer(&writer, name));
    assert(waveform_poll_reader(&reader, name) == 1);
    assert(waveform_push(writer.ring, 1, input, output));
    assert(waveform_pop(reader.ring, &block) && block.sequence == 1);
    waveform_close_writer(&writer, name);
    assert(waveform_poll_reader(&reader, name) == 0);
    snprintf(lock_name, sizeof(lock_name), "%s.writer", name);
    shm_unlink(lock_name);
    puts("PASS: POSIX shared memory, single writer/reader and reconnect");
}
#endif

int main(void)
{
    check_ring();
    check_udp_packet();
#ifndef _WIN32
    check_shared_memory();
#endif
    return 0;
}
