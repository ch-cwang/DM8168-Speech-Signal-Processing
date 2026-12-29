#define _GNU_SOURCE
#include "waveform_shm.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int waveform_open_writer(WaveformWriter *writer, const char *name)
{
    char lock_name[80];
    int fd;
    WaveformRing *ring;

    /* Keep a separate lock open for the lifetime of this producer. */
    snprintf(lock_name, sizeof(lock_name), "%s.writer", name);
    writer->lock_fd = shm_open(lock_name, O_CREAT | O_RDWR, 0660);
    if (writer->lock_fd < 0)
        return 0;
    if (flock(writer->lock_fd, LOCK_EX | LOCK_NB) != 0)
        goto fail;

    /* A fresh object also replaces data left by a crashed producer. */
    shm_unlink(name);
    fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0660);
    if (fd < 0)
        goto fail;
    ring = MAP_FAILED;
    if (ftruncate(fd, (off_t)sizeof(*ring)) == 0)
        ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ring == MAP_FAILED) {
        shm_unlink(name);
        goto fail;
    }
    memset(ring, 0, sizeof(*ring));
    waveform_store(&ring->ready, WAVEFORM_ABI);
    writer->ring = ring;
    return 1;

fail:
    close(writer->lock_fd);
    writer->lock_fd = -1;
    return 0;
}

void waveform_close_writer(WaveformWriter *writer, const char *name)
{
    WaveformRing *ring = writer->ring;
    if (ring != NULL) {
        waveform_store(&ring->ready, 0);
        shm_unlink(name);
        munmap(ring, sizeof(*ring));
        writer->ring = NULL;
    }
    if (writer->lock_fd >= 0) {
        close(writer->lock_fd);
        writer->lock_fd = -1;
    }
}

void waveform_close_reader(WaveformReader *reader)
{
    if (reader->ring != NULL)
        munmap(reader->ring, sizeof(*reader->ring));
    if (reader->fd >= 0)
        close(reader->fd);
    reader->ring = NULL;
    reader->fd = -1;
}

int waveform_poll_reader(WaveformReader *reader, const char *name)
{
    int fd = shm_open(name, O_RDWR, 0);
    struct stat current;
    struct stat opened;
    WaveformRing *ring;

    if (fd < 0) {
        waveform_close_reader(reader);
        return 0;
    }
    if (fstat(fd, &current) == 0 && reader->fd >= 0 &&
            fstat(reader->fd, &opened) == 0 &&
            current.st_dev == opened.st_dev && current.st_ino == opened.st_ino &&
            waveform_load(&reader->ring->ready) == WAVEFORM_ABI) {
        close(fd);
        return 2;
    }
    waveform_close_reader(reader);
    if (fstat(fd, &current) != 0 || current.st_size != (off_t)sizeof(*ring) ||
            flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return 0;
    }
    ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED) {
        close(fd);
        return 0;
    }
    if (waveform_load(&ring->ready) != WAVEFORM_ABI) {
        munmap(ring, sizeof(*ring));
        close(fd);
        return 0;
    }
    /* Discard queued display data when a viewer starts or reconnects. */
    waveform_store(&ring->tail, waveform_load(&ring->head));
    reader->fd = fd;
    reader->ring = ring;
    return 1;
}
