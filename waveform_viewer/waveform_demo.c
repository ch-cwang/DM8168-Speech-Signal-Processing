#define _POSIX_C_SOURCE 200809L
#include "waveform_shm.h"
#include "waveform_udp.h"

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t running = 1;

static void stop_demo(int signum)
{
    (void)signum;
    running = 0;
}

int main(int argc, char **argv)
{
    WaveformWriter writer = { -1, NULL };
    struct timespec period = { 0, 1000000000LL * WAVEFORM_FRAMES / WAVEFORM_RATE };
    const double turn = 6.283185307179586;
    uint32_t sequence = 0;
    int16_t input[WAVEFORM_FRAMES];
    int16_t output[WAVEFORM_FRAMES * 2];
    int udp_fd = -1;

    signal(SIGINT, stop_demo);
    signal(SIGTERM, stop_demo);
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [destination IPv4 address]\n", argv[0]);
        return 1;
    }
    if (argc == 2)
        udp_fd = waveform_udp_open(argv[1]);
    if ((argc == 2 && udp_fd < 0) ||
            (argc == 1 && !waveform_open_writer(&writer, WAVEFORM_DEMO_NAME))) {
        fprintf(stderr, "Cannot open demo waveform transport.\n");
        return 1;
    }
    puts("Publishing simulated input and stereo output. Press Ctrl+C to stop.");
    while (running) {
        const double motion = 0.5 + 0.45 * sin(turn * (sequence % 172u) / 172.0);
        const double envelope = 0.75 + 0.25 * sin(turn * (sequence % 43u) / 43.0);
        unsigned int i;

        for (i = 0; i < WAVEFORM_FRAMES; ++i) {
            const uint32_t phase = ((sequence % 441u) * WAVEFORM_FRAMES + i) % 441u;
            input[i] = (int16_t)(18000.0 * envelope * sin(turn * phase / 441.0));
            output[2 * i] = (int16_t)(input[i] * motion);
            output[2 * i + 1] = (int16_t)(input[i] * (1.0 - motion));
        }
        ++sequence;
        if (udp_fd >= 0)
            waveform_udp_send(udp_fd, sequence, input, output);
        else
            waveform_push(writer.ring, sequence, input, output);
        nanosleep(&period, NULL);
    }
    waveform_close_writer(&writer, WAVEFORM_DEMO_NAME);
    if (udp_fd >= 0)
        close(udp_fd);
    return 0;
}
