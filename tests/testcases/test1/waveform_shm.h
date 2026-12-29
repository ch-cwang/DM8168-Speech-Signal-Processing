#ifndef WAVEFORM_SHM_H
#define WAVEFORM_SHM_H

#include "waveform_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int lock_fd; /* Initial value is -1. */
    WaveformRing *ring;
} WaveformWriter;

int waveform_open_writer(WaveformWriter *writer, const char *name);
void waveform_close_writer(WaveformWriter *writer, const char *name);

typedef struct {
    int fd; /* Initial value is -1. */
    WaveformRing *ring;
} WaveformReader;

/* Returns 1 on attach, 0 while waiting, and 2 if still attached. */
int waveform_poll_reader(WaveformReader *reader, const char *name);
void waveform_close_reader(WaveformReader *reader);

#ifdef __cplusplus
}
#endif

#endif
