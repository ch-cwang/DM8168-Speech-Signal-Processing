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
 * TX/RX 各使用一个共享 head/tail 环，直接管理对应的 PCM 数据区。
 * head 由生产者推进，tail 由消费者推进。
 */
#define RING_SLOTS BLOCK_COUNT
#define POLL_SPIN_LIMIT 8u
#define HOST_POLL_SLEEP_US 50u
#define DSP_POLL_SLEEP_TICKS 1u

typedef struct {
  volatile uint32_t head;
  volatile uint32_t tail;
} block_ring_t;

typedef struct {
  block_ring_t tx;                    /* ARM 生产，DSP 消费 */
  block_ring_t rx;                    /* DSP 生产，ARM 消费 */
  volatile int32_t shutdown;
  /*
   * 动态空间音效状态，供 ARM 侧观测和调试。
   * DSP 在每个音频块开始时更新，不影响 TX/RX 数据布局。
   */
  volatile uint32_t motion_block;
  volatile uint32_t motion_segment;
  volatile uint32_t motion_weight_a_q15;
  volatile uint32_t motion_weight_b_q15;
} shm_ctrl_t;

/* 控制块向前按 64 字节对齐，保证后面的音频块仍有自然对齐。 */
#define SHM_CTRL_SIZE ((uint32_t)((sizeof(shm_ctrl_t) + 63u) & ~63u))

/*
 * 生产者必须先把数据写完，再发布 head；消费者必须在完成读取后推进 tail。
 */
#if defined(__arm__)
#define MEM_BARRIER() __sync_synchronize()
#else
#define MEM_BARRIER() ((void)0)
#endif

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

#endif /* APPCOMMON_H_ */
