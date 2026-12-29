#include "waveform_udp.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int waveform_udp_open(const char *ipv4)
{
    struct sockaddr_in remote = { 0 };
    int fd;
    remote.sin_family = AF_INET;
    remote.sin_port = htons(WAVEFORM_PORT);
    if (inet_pton(AF_INET, ipv4, &remote.sin_addr) != 1)
        return -1;
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0 && connect(fd, (const struct sockaddr *)&remote, sizeof(remote)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void waveform_udp_send(int fd, uint32_t sequence, const int16_t *input,
                       const int16_t *output)
{
    WaveformEnvelope envelope;
    uint8_t packet[WAVEFORM_PACKET_BYTES];
    waveform_envelope(&envelope, sequence, input, output);
    waveform_encode(&envelope, packet);
    /* Display data may be dropped. The audio thread never waits for UDP. */
    (void)send(fd, packet, sizeof(packet), MSG_DONTWAIT);
}
