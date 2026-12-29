#ifndef WAVEFORM_UDP_H
#define WAVEFORM_UDP_H

#include "waveform_ring.h"

#define WAVEFORM_PORT 48168
#define WAVEFORM_CHANNELS 3u
#define WAVEFORM_BUCKETS 64u
#define WAVEFORM_PACKET_BYTES (8u + WAVEFORM_CHANNELS * WAVEFORM_BUCKETS * 4u)
#define WAVEFORM_UDP_MAGIC 0x31574644u /* DFW1 */

typedef struct {
    int16_t low;
    int16_t high;
} WaveformPeak;

typedef struct {
    uint32_t sequence;
    WaveformPeak peaks[WAVEFORM_CHANNELS][WAVEFORM_BUCKETS];
} WaveformEnvelope;

static inline void waveform_envelope(WaveformEnvelope *data, uint32_t sequence,
                                     const int16_t *input, const int16_t *output)
{
    unsigned int channel, bucket, i;
    const unsigned int step = WAVEFORM_FRAMES / WAVEFORM_BUCKETS;
    data->sequence = sequence;
    for (channel = 0; channel < WAVEFORM_CHANNELS; ++channel) {
        const unsigned int stride = channel == 0 ? 1 : 2;
        const int16_t *samples = channel == 0 ? input : output + channel - 1;
        for (bucket = 0; bucket < WAVEFORM_BUCKETS; ++bucket) {
            WaveformPeak *peak = &data->peaks[channel][bucket];
            const unsigned int start = bucket * step * stride;
            peak->low = peak->high = samples[start];
            for (i = 1; i < step; ++i) {
                const int16_t sample = samples[start + i * stride];
                if (sample < peak->low)
                    peak->low = sample;
                if (sample > peak->high)
                    peak->high = sample;
            }
        }
    }
}

static inline void waveform_put_le(uint8_t *out, uint32_t value, unsigned int n)
{
    unsigned int i;
    for (i = 0; i < n; ++i)
        out[i] = (uint8_t)(value >> (8 * i));
}

static inline uint32_t waveform_get_le(const uint8_t *in, unsigned int n)
{
    unsigned int i;
    uint32_t value = 0;
    for (i = 0; i < n; ++i)
        value |= (uint32_t)in[i] << (8 * i);
    return value;
}

static inline void waveform_encode(const WaveformEnvelope *data, uint8_t *packet)
{
    unsigned int channel, bucket;
    waveform_put_le(packet, WAVEFORM_UDP_MAGIC, 4);
    waveform_put_le(packet + 4, data->sequence, 4);
    packet += 8;
    for (channel = 0; channel < WAVEFORM_CHANNELS; ++channel) {
        for (bucket = 0; bucket < WAVEFORM_BUCKETS; ++bucket, packet += 4) {
            const WaveformPeak *peak = &data->peaks[channel][bucket];
            waveform_put_le(packet, (uint16_t)peak->low, 2);
            waveform_put_le(packet + 2, (uint16_t)peak->high, 2);
        }
    }
}

static inline int waveform_decode(WaveformEnvelope *data, const uint8_t *packet,
                                  size_t bytes)
{
    unsigned int channel, bucket;
    if (bytes != WAVEFORM_PACKET_BYTES || waveform_get_le(packet, 4) != WAVEFORM_UDP_MAGIC)
        return 0;
    data->sequence = waveform_get_le(packet + 4, 4);
    packet += 8;
    for (channel = 0; channel < WAVEFORM_CHANNELS; ++channel) {
        for (bucket = 0; bucket < WAVEFORM_BUCKETS; ++bucket, packet += 4) {
            WaveformPeak *peak = &data->peaks[channel][bucket];
            peak->low = (int16_t)waveform_get_le(packet, 2);
            peak->high = (int16_t)waveform_get_le(packet + 2, 2);
            if (peak->low > peak->high)
                return 0;
        }
    }
    return 1;
}

#ifdef __cplusplus
extern "C" {
#endif

int waveform_udp_open(const char *ipv4);
void waveform_udp_send(int fd, uint32_t sequence, const int16_t *input,
                       const int16_t *output);

#ifdef __cplusplus
}
#endif

#endif
