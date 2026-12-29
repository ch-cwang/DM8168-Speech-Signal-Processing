/*
 *  Copyright (c) 2010-2011, Texas Instruments Incorporated
 *  All rights reserved.
 *
 *  本文件在 TI RPE copy 例程基础上改写，用于 DM8168 实时空间音效：
 *  ALSA 单声道采集 -> head/tail 无锁块环 -> worker 调 Rpe_process
 *  -> 立体声播放。原始 syslink 项目的实时链路结构在此保留。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <sys/time.h>

#include <alsa/asoundlib.h>

#include <ti/Std.h>
#include <ti/xdais/dm/ispeech1_pcm.h>
#include <ti/xdais/dm/isphdec1.h>
#include <ti/syslink/utils/IHeap.h>
#include <ti/syslink/utils/Memory.h>
#include <ti/ipc/SharedRegion.h>
#include <ti/xdais/dm/iauddec1.h>

#include "ti/rpe.h"
#include "system_init.h"
#include "block_ring.h"
#include "waveform_shm.h"
#include "waveform_udp.h"

#define PERIOD_FRAMES     1024
#define REC_FRAME_BYTES   2      /* 单声道 16bit */
#define PLAY_FRAME_BYTES  4      /* 立体声 16bit */
#define REC_BLOCK_BYTES   (PERIOD_FRAMES * REC_FRAME_BYTES)
#define PLAY_BLOCK_BYTES  (PERIOD_FRAMES * PLAY_FRAME_BYTES)

#if PERIOD_FRAMES != WAVEFORM_FRAMES
#error "The waveform format must match the audio block size"
#endif

static volatile int g_running = 1;
static WaveformWriter waveform_writer = { -1, NULL };
static int waveform_udp_fd = -1;

static snd_pcm_t *handle_cap = NULL;
static snd_pcm_t *handle_play = NULL;

/* ARM 本地 head/tail 无锁块环与 PCMC 池 */
static block_ring_t tx_ring;
static block_ring_t rx_ring;
static int16_t tx_pool[BLOCK_COUNT][PERIOD_FRAMES];
static int16_t rx_pool[BLOCK_COUNT][PERIOD_FRAMES * 2];

/* RPE 相关全局状态 */
static Rpe_ClientHandle clientHandle = NULL;
static Rpe_CallDescHandle processCallDesc = NULL;
static XDM1_SingleBufDesc *inBufDesc = NULL;
static XDM1_SingleBufDesc *outBufDesc = NULL;
static ISPHDEC1_InArgs *decInArgs = NULL;
static ISPHDEC1_OutArgs *decOutArgs = NULL;
static uint8_t *rpeInBuf = NULL;
static uint16_t *rpeOutBuf = NULL;
static uint32_t rpeInSize = 0;
static uint32_t rpeOutSize = 0;
static IHeap_Handle rpeHeap = NULL;
static double processTimeSumUs = 0.0;
static double processTimeMaxUs = 0.0;
static unsigned long processCallCount = 0;

static double now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000000.0 + (double)tv.tv_usec;
}

static int setup_alsa(snd_pcm_t **handle, snd_pcm_stream_t stream)
{
    snd_pcm_hw_params_t *params;
    snd_pcm_sw_params_t *swparams;
    unsigned int val = 44100;
    int dir = 0;
    snd_pcm_uframes_t frames = PERIOD_FRAMES;
    snd_pcm_uframes_t buffer_size = frames * 6;
    unsigned int channels =
        (stream == SND_PCM_STREAM_CAPTURE) ? 1 : 2;

    if (snd_pcm_open(handle, "default", stream, 0) < 0)
        return -1;

    snd_pcm_hw_params_malloc(&params);
    snd_pcm_hw_params_any(*handle, params);
    snd_pcm_hw_params_set_access(*handle, params,
                                 SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(*handle, params,
                                 SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(*handle, params, channels);
    snd_pcm_hw_params_set_rate_near(*handle, params, &val, &dir);
    snd_pcm_hw_params_set_period_size_near(*handle, params, &frames, &dir);
    snd_pcm_hw_params_set_buffer_size_near(*handle, params, &buffer_size);

    if (snd_pcm_hw_params(*handle, params) < 0) {
        snd_pcm_hw_params_free(params);
        return -1;
    }
    snd_pcm_hw_params_free(params);

    snd_pcm_sw_params_malloc(&swparams);
    snd_pcm_sw_params_current(*handle, swparams);
    if (stream == SND_PCM_STREAM_PLAYBACK) {
        snd_pcm_sw_params_set_start_threshold(*handle, swparams,
                                              frames * 3);
        snd_pcm_sw_params_set_avail_min(*handle, swparams, frames);
    }
    snd_pcm_sw_params(*handle, swparams);
    snd_pcm_sw_params_free(swparams);

    return 0;
}

static int wait_tx_space(void)
{
    unsigned spins = 0;

    while (g_running) {
        if (!block_ring_full(&tx_ring))
            return 0;
        if (++spins < POLL_SPIN_LIMIT) {
            sched_yield();
        } else {
            usleep(HOST_POLL_SLEEP_US);
            spins = 0;
        }
    }
    return -1;
}

static int wait_rx_data(void)
{
    unsigned spins = 0;

    while (g_running) {
        if (!block_ring_empty(&rx_ring))
            return 0;
        if (++spins < POLL_SPIN_LIMIT) {
            sched_yield();
        } else {
            usleep(HOST_POLL_SLEEP_US);
            spins = 0;
        }
    }
    return -1;
}

static void *thread_record(void *arg)
{
    (void)arg;

    while (g_running) {
        uint32_t idx;
        int frames_left;
        int offset;
        int rc;

        if (wait_tx_space() != 0)
            break;
        idx = block_ring_write_slot(&tx_ring);

        frames_left = PERIOD_FRAMES;
        offset = 0;
        while ((frames_left > 0) && g_running) {
            rc = snd_pcm_readi(handle_cap,
                               (char *)tx_pool[idx] + offset,
                               frames_left);
            if (rc < 0) {
                if (!g_running)
                    break;
                if (rc == -EAGAIN)
                    continue;
                rc = snd_pcm_recover(handle_cap, rc, 0);
                if (rc < 0) {
                    g_running = 0;
                    break;
                }
            } else {
                frames_left -= rc;
                offset += rc * REC_FRAME_BYTES;
            }
        }

        if (!g_running)
            break;
        block_ring_publish(&tx_ring);
    }

    return NULL;
}

static void *thread_process(void *arg)
{
    int32_t status;
    (void)arg;

    while (g_running) {
        uint32_t tx_idx;
        uint32_t rx_idx;
        unsigned spins = 0;

        while (g_running) {
            if (!block_ring_empty(&tx_ring) &&
                !block_ring_full(&rx_ring))
                break;
            if (++spins < POLL_SPIN_LIMIT) {
                sched_yield();
            } else {
                usleep(HOST_POLL_SLEEP_US);
                spins = 0;
            }
        }
        if (!g_running)
            break;

        tx_idx = block_ring_read_slot(&tx_ring);
        rx_idx = block_ring_write_slot(&rx_ring);

        memcpy(rpeInBuf, tx_pool[tx_idx], REC_BLOCK_BYTES);
        inBufDesc->buf = (XDAS_Int8 *)rpeInBuf;
        inBufDesc->bufSize = rpeInSize;
        outBufDesc->buf = (XDAS_Int8 *)rpeOutBuf;
        outBufDesc->bufSize = rpeOutSize;

        {
            double startUs = now_us();
            double elapsedUs;

        status = Rpe_process(processCallDesc);
            elapsedUs = now_us() - startUs;
            processTimeSumUs += elapsedUs;
            if (elapsedUs > processTimeMaxUs)
                processTimeMaxUs = elapsedUs;
            processCallCount++;
        }
        if (RPE_S_SUCCESS != status) {
            printf("Rpe_process failed, status: %d\n", status);
            g_running = 0;
            break;
        }

        memcpy(rx_pool[rx_idx], rpeOutBuf, PLAY_BLOCK_BYTES);
        block_ring_release(&tx_ring);
        block_ring_publish(&rx_ring);
        /* The RPE buffers are still owned by this thread. The playback
         * thread can consume its published block while we copy a snapshot. */
        if (waveform_udp_fd >= 0)
            waveform_udp_send(waveform_udp_fd, (uint32_t)processCallCount,
                              (const int16_t *)rpeInBuf, (const int16_t *)rpeOutBuf);
        else if (waveform_writer.ring != NULL)
            waveform_push(waveform_writer.ring, (uint32_t)processCallCount,
                          rpeInBuf, rpeOutBuf);
    }

    return NULL;
}

static void *thread_play(void *arg)
{
    (void)arg;

    while (g_running) {
        uint32_t idx;
        int frames_left;
        int offset;
        int rc;

        if (wait_rx_data() != 0)
            break;
        idx = block_ring_read_slot(&rx_ring);

        frames_left = PERIOD_FRAMES;
        offset = 0;
        while ((frames_left > 0) && g_running) {
            rc = snd_pcm_writei(handle_play,
                                (char *)rx_pool[idx] + offset,
                                frames_left);
            if (rc < 0) {
                if (!g_running)
                    break;
                if (rc == -EAGAIN)
                    continue;
                rc = snd_pcm_recover(handle_play, rc, 0);
                if (rc < 0) {
                    g_running = 0;
                    break;
                }
            } else {
                frames_left -= rc;
                offset += rc * PLAY_FRAME_BYTES;
            }
        }

        if (!g_running)
            break;
        block_ring_release(&rx_ring);
    }

    return NULL;
}

static int rpe_setup(void)
{
    ISPHDEC1_Params decParams = { 0 };
    Rpe_Attributes instAttr = { 0 };
    ISPHDEC1_Cmd *cmdId = NULL;
    ISPHDEC1_DynamicParams *decDynParams = NULL;
    ISPHDEC1_Status *decStatus = NULL;
    Rpe_CallDescHandle controlCallDesc = NULL;
    int32_t status;

    decParams.size = sizeof(ISPHDEC1_Params);
    decParams.compandingLaw = ISPEECH1_PCM_COMPAND_DEFAULT;
    decParams.packingType = 0;
    decParams.codecSelection = 0;
    decParams.bitRate = 0;
    decParams.reserved = 0;

    instAttr.priority = RPE_PROCESSING_PRIORITY_MEDIUM;
    instAttr.inBufCpuAccessMode = RPE_CPU_ACCESS_MODE_WRITE;
    instAttr.outBufCpuAccessMode = RPE_CPU_ACCESS_MODE_READ;

    status = Rpe_create("SPHDEC1_COPY_TI", &instAttr, &decParams,
                        &clientHandle);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_create failed, status: %d\n", status);
        return -1;
    }

    status = Rpe_acquireCallDescriptor(clientHandle, RPE_CALL_DESC_CONTROL,
                                       &controlCallDesc, &cmdId,
                                       &decDynParams, &decStatus);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_acquireCallDescriptor(control) failed, status: %d\n", status);
        return -1;
    }

    *cmdId = XDM_GETBUFINFO;
    decDynParams->size = sizeof(*decDynParams);
    decStatus->size = sizeof(*decStatus);
    status = Rpe_control(controlCallDesc);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_control(GETBUFINFO) failed, status: %d\n", status);
        return -1;
    }

    status = Rpe_acquireCallDescriptor(clientHandle, RPE_CALL_DESC_PROCESS,
                                       &processCallDesc, &inBufDesc,
                                       &outBufDesc, &decInArgs, &decOutArgs);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_acquireCallDescriptor(process) failed, status: %d\n", status);
        return -1;
    }

    rpeInSize = decStatus->bufInfo.minInBufSize[0];
    rpeOutSize = decStatus->bufInfo.minOutBufSize[0];
    inBufDesc->bufSize = rpeInSize;
    outBufDesc->bufSize = rpeOutSize;

    rpeHeap = SharedRegion_getHeap(IPC_SR_FRAME_BUFFERS_ID);
    rpeInBuf = (uint8_t *)Memory_alloc(rpeHeap, rpeInSize, 128, NULL);
    rpeOutBuf = (uint16_t *)Memory_alloc(rpeHeap, rpeOutSize, 128, NULL);
    if ((rpeInBuf == NULL) || (rpeOutBuf == NULL)) {
        printf("RPE buffer allocation failed\n");
        return -1;
    }

    inBufDesc->buf = (XDAS_Int8 *)rpeInBuf;
    outBufDesc->buf = (XDAS_Int8 *)rpeOutBuf;

    *cmdId = XDM_SETDEFAULT;
    decDynParams->size = sizeof(*decDynParams);
    decStatus->size = sizeof(*decStatus);
    status = Rpe_control(controlCallDesc);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_control(SETDEFAULT) failed, status: %d\n", status);
        return -1;
    }

    *cmdId = XDM_SETPARAMS;
    decDynParams->size = sizeof(*decDynParams);
    decStatus->size = sizeof(*decStatus);
    status = Rpe_control(controlCallDesc);
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_control(SETPARAMS) failed, status: %d\n", status);
        return -1;
    }

    decInArgs->size = sizeof(*decInArgs);
    decOutArgs->size = sizeof(*decOutArgs);
    decOutArgs->extendedError = XDM_EOK;

    printf("RPE buffers: in=%u bytes (mono), out=%u bytes (stereo)\n",
           (unsigned)rpeInSize, (unsigned)rpeOutSize);

    return 0;
}

int main(int argc, char **argv)
{
    pthread_t tid_record;
    pthread_t tid_process;
    pthread_t tid_play;
    int32_t status;
    const char *waveform_host = getenv("DM8168_WAVEFORM_HOST");

    (void)argc;
    (void)argv;

    printf(" RPE real-time spatial audio (ALSA + lock-free rings) \n");
    printf("======================\n");
    fflush(stdout);

    System_procInit();

    status = Rpe_init();
    if (RPE_S_SUCCESS != status) {
        printf("Rpe_init failed, status: %d\n", status);
        System_procDeInit();
        return -1;
    }

    if (rpe_setup() != 0) {
        printf("rpe_setup failed\n");
        Rpe_deinit();
        System_procDeInit();
        return -1;
    }

    block_ring_init(&tx_ring);
    block_ring_init(&rx_ring);

    if (setup_alsa(&handle_cap, SND_PCM_STREAM_CAPTURE) < 0) {
        printf("ALSA capture open failed\n");
        Rpe_deinit();
        System_procDeInit();
        return -1;
    }
    if (setup_alsa(&handle_play, SND_PCM_STREAM_PLAYBACK) < 0) {
        printf("ALSA playback open failed\n");
        snd_pcm_close(handle_cap);
        Rpe_deinit();
        System_procDeInit();
        return -1;
    }

    if (waveform_host != NULL && *waveform_host != '\0') {
        waveform_udp_fd = waveform_udp_open(waveform_host);
        if (waveform_udp_fd < 0)
            fprintf(stderr, "Waveform UDP unavailable; continuing audio playback.\n");
        else
            printf("Waveform UDP destination: %s:%d\n", waveform_host, WAVEFORM_PORT);
    } else if (!waveform_open_writer(&waveform_writer, WAVEFORM_NAME))
        fprintf(stderr, "Waveform sharing unavailable; continuing audio playback.\n");

    pthread_create(&tid_record, NULL, thread_record, NULL);
    pthread_create(&tid_process, NULL, thread_process, NULL);
    pthread_create(&tid_play, NULL, thread_play, NULL);

    printf("\n>>> System running. Press [ENTER] to exit <<<\n");
    getchar();

    g_running = 0;
    if (handle_cap != NULL)
        snd_pcm_drop(handle_cap);
    if (handle_play != NULL)
        snd_pcm_drop(handle_play);

    pthread_join(tid_record, NULL);
    pthread_join(tid_process, NULL);
    pthread_join(tid_play, NULL);

    waveform_close_writer(&waveform_writer, WAVEFORM_NAME);
    if (waveform_udp_fd >= 0)
        close(waveform_udp_fd);

    if (handle_cap != NULL)
        snd_pcm_close(handle_cap);
    if (handle_play != NULL)
        snd_pcm_close(handle_play);

    Memory_free(rpeHeap, rpeInBuf, rpeInSize);
    Memory_free(rpeHeap, rpeOutBuf, rpeOutSize);
    Rpe_delete(clientHandle);
    Rpe_deinit();
    System_procDeInit();

    if (processCallCount != 0) {
        printf("Rpe_process timing: avg=%.3f ms, max=%.3f ms, blocks=%lu\n",
               processTimeSumUs / (double)processCallCount / 1000.0,
               processTimeMaxUs / 1000.0,
               processCallCount);
    }
    printf("Test completed\n");
    return 0;
}
