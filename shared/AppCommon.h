#ifndef APPCOMMON_H_
#define APPCOMMON_H_

#include <stdint.h>

#define SHARED_REGION_1             1

#define APP_CMD_NOP                 0x00000000
#define APP_SPTR_LADDR              0x10000000
#define APP_SPTR_HADDR              0x20000000
#define APP_SPTR_ADDR_ACK           0x30000000
#define APP_CMD_SHUTDOWN            0x40000000
#define APP_CMD_SHUTDOWN_ACK        0x50000000

#define APP_E_FAILURE               0xE0000000
#define APP_E_OVERFLOW              0xE0000001
#define APP_SPTR_MASK               0x0000FFFF

/**
 * @name Core Audio Quality Parameters
 * @brief 44100 Hz, mono capture and stereo playback, S16_LE
 * @{
 */
#define PERIOD_FRAMES               1024  /**< 每周期采样点数（44.1kHz，约 23.2ms） */
#define CHANNELS_REC                1     /**< 录音：单声道 */
#define CHANNELS_PLAY               2     /**< 播放：立体声（左右耳） */
#define BYTES_PER_SAMPLE            2     /**< 16-bit = 2 字节 */
#define BYTES_PER_REC_FRAME         (CHANNELS_REC  * BYTES_PER_SAMPLE) /**< 录音帧 2 字节 */
#define BYTES_PER_PLAY_FRAME        (CHANNELS_PLAY * BYTES_PER_SAMPLE) /**< 播放帧 4 字节 */
#define BLOCK_SIZE_MONO             (PERIOD_FRAMES * BYTES_PER_REC_FRAME)  /**< 2048 字节/录音块 */
#define BLOCK_SIZE_STEREO           (PERIOD_FRAMES * BYTES_PER_PLAY_FRAME) /**< 4096 字节/播放块 */
#define BLOCK_COUNT                 20    /**< 单向 20 块 */
/** @} */

#define REC_HALF_SIZE               (BLOCK_SIZE_MONO * BLOCK_COUNT)
#define PLAY_HALF_SIZE              (BLOCK_SIZE_STEREO * BLOCK_COUNT)
#define FULL_BUFFER_SIZE            (REC_HALF_SIZE + PLAY_HALF_SIZE)

/*
 * 核间数据流使用四条单生产者-单消费者环形队列。
 * 队列中只传递 PCM 块索引，不复制音频数据。
 */
#define RING_CAP 32u

typedef struct {
  volatile uint32_t head;             /* 消费者更新 */
  volatile uint32_t tail;             /* 生产者更新 */
  volatile uint32_t slot[RING_CAP];
} spsc_ring_t;

typedef struct {
  spsc_ring_t rec_ready;              /* ARM -> DSP：录音块就绪 */
  spsc_ring_t play_done;              /* ARM -> DSP：播放块可复用 */
  spsc_ring_t play_ready;             /* DSP -> ARM：播放块就绪 */
  spsc_ring_t rec_done;               /* DSP -> ARM：录音块可复用 */
  volatile int32_t shutdown;
} shm_ctrl_t;

/* 控制块向前按 64 字节对齐，保证后面的音频块仍有自然对齐。 */
#define SHM_CTRL_SIZE ((uint32_t)((sizeof(shm_ctrl_t) + 63u) & ~63u))

/*
 * ARM 侧使用 GCC 的同步屏障。DSP 侧的共享区 SR1 配置为 no-cache，
 * 槽位和索引均为 volatile；当前工具链若提供内存屏障内在函数，可在此替换。
 */
#if defined(__arm__)
#define MEM_BARRIER() __sync_synchronize()
#else
#define MEM_BARRIER() ((void)0)
#endif

static inline void ring_init(spsc_ring_t *ring) {
  ring->head = 0;
  ring->tail = 0;
}

static inline int ring_push(spsc_ring_t *ring, uint32_t value) {
  uint32_t tail = ring->tail;
  uint32_t next = (tail + 1u) & (RING_CAP - 1u);
  if (next == ring->head)
    return -1;
  ring->slot[tail & (RING_CAP - 1u)] = value;
  MEM_BARRIER();
  ring->tail = next;
  return 0;
}

static inline int ring_pop(spsc_ring_t *ring, uint32_t *value) {
  uint32_t head = ring->head;
  if (head == ring->tail)
    return -1;
  *value = ring->slot[head & (RING_CAP - 1u)];
  MEM_BARRIER();
  ring->head = (head + 1u) & (RING_CAP - 1u);
  return 0;
}

#endif /* APPCOMMON_H_ */
