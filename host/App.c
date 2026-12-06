
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ALSA_PCM_NEW_HW_PARAMS_API
#include <alsa/asoundlib.h>
#include <ti/syslink/Std.h>
#include <ti/ipc/Notify.h>
#include <ti/ipc/SharedRegion.h>
#include <ti/syslink/utils/Memory.h>

#include "../shared/AppCommon.h"
#include "../shared/SystemCfg.h"
#include "App.h"

#define QUEUESIZE 8

/**
 * @brief Control command queue (Receives ACK from DSP)
 *        (控制命令队列，接收 DSP 发来的 ACK)
 */
typedef struct {
  UInt32 queue[QUEUESIZE];
  UInt head;
  UInt tail;
  UInt32 error;
  sem_t semH;
} Event_Queue;

/**
 * @brief Host core global context structure
 *        (Host 核心全局上下文结构体)
 */
typedef struct {
  Event_Queue eventQueue;
  UInt16 remoteProcId;
  UInt16 lineId;
  UInt32 eventId;
  Char *bufferPtr;
  shm_ctrl_t *ctrl;
  Char *audioBase;
} App_Module;

static App_Module Module;
static volatile int g_running = 1;



/* Global ALSA file handles, used to forcefully break hardware read/write blocking when main thread requests exit (全局化 ALSA 句柄，用于强行打断底层阻塞) */
static snd_pcm_t *handle_cap = NULL;
static snd_pcm_t *handle_play = NULL;

static UInt32 App_waitForEvent(Event_Queue *eventQueue);
static Void App_notifyCB(UInt16 procId, UInt16 lineId, UInt32 eventId, UArg arg,
                         UInt32 payload);
void *thread_record(void *arg);
void *thread_play(void *arg);

static int App_wait_tx_space(void) {
  UInt32 spins = 0;
  while (g_running) {
    if (!block_ring_full(&Module.ctrl->tx))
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

static int App_wait_rx_data(void) {
  UInt32 spins = 0;
  while (g_running) {
    if (!block_ring_empty(&Module.ctrl->rx))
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

/**
 * @brief Industrial-grade ALSA hardware and software parameter configuration
 *        (工业级 ALSA 硬件与软件参数配置函数)
 * @param handle Pointer to PCM handle pointer (指向声卡句柄指针的指针)
 * @param stream SND_PCM_STREAM_CAPTURE or SND_PCM_STREAM_PLAYBACK
 * @return 0 on success, -1 on failure
 */
int setup_alsa(snd_pcm_t **handle, snd_pcm_stream_t stream) {
  snd_pcm_hw_params_t
      *params; // 声明硬件参数结构体指针，用于配置采样率、位深、物理通道等
  snd_pcm_sw_params_t *
      swparams; // 声明软件参数结构体指针，用于配置内核层面的触发阈值、水位线等流控策略

  /* 核心音质定义 */
  unsigned int val =
      44100;   // 采样率 44100Hz（与原始 HRIR 一致）
  int dir = 0; // 存放配置时的方向指示 (0 表示精确匹配，无上下浮动)

  /* 核心流控参数定义 */
  snd_pcm_uframes_t frames =
      PERIOD_FRAMES; // ALSA period：每块 1024 帧，44.1 kHz 下约 23.2 ms
                     // 触发一次中断，通知 ARM 搬数据

  /* 将硬件底层的 DMA 环形缓冲总池子放大到 6 个周期 (即 6 * 20ms = 120ms)。
     这意味着即使 Linux 操作系统因为调度其他任务卡顿了长达 100 毫秒，
     底层的声卡芯片依然有数据可播、有空间可录，绝对不会发生 Underrun/Overrun
     报错！*/
  snd_pcm_uframes_t buffer_size = frames * 6;

  /* 尝试打开默认的声卡设备 ("default")。若设备被独占或不存在则返回 -1 销毁线程
   */
  if (snd_pcm_open(handle, "default", stream, 0) < 0)
    return -1;

  /* --------------------------------------------------------------------------
   */
  /* 第一阶段：配置物理声卡的硬件参数 (Hardware Parameters) */
  /* --------------------------------------------------------------------------
   */
  snd_pcm_hw_params_malloc(
      &params); // 在堆内存中为硬件参数结构体分配空间
  snd_pcm_hw_params_any(*handle,
                        params); // 将该声卡支持的所有全量默认配置选项填入
                                 // params 中，作为修改的基础

  /* 设定数据交错模式。INTERLEAVED 意味着双声道数据在内存中是左右左右交错存放的
   * (L R L R L R) */
  snd_pcm_hw_params_set_access(*handle, params,
                               SND_PCM_ACCESS_RW_INTERLEAVED);

  /* 设定量化位深格式：Signed 16-bit Little Endian
   * (16位有符号小端序)。这是最经典的 CD 级位深格式 */
  snd_pcm_hw_params_set_format(*handle, params,
                               SND_PCM_FORMAT_S16_LE);

  /* 声道数：录音单声道，播放立体声 */
  snd_pcm_hw_params_set_channels(
      *handle, params,
      (stream == SND_PCM_STREAM_CAPTURE) ? CHANNELS_REC : CHANNELS_PLAY);

  /* 设定采样率。_near 允许声卡选择最接近 44.1 kHz 的支持值。 */
  snd_pcm_hw_params_set_rate_near(*handle, params, &val, &dir);

  /* 设定中断周期大小（1024 帧）。 */
  snd_pcm_hw_params_set_period_size_near(*handle, params, &frames,
                                         &dir);

  /* 设定底层 DMA 环形缓冲区的总容量 (5760帧/120ms) */
  snd_pcm_hw_params_set_buffer_size_near(*handle, params,
                                         &buffer_size);

  /* 所有的硬件需求打包完毕，正式下发给 Linux
   * 内核与底层硬件执行。若配置存在冲突则返回负数 */
  if (snd_pcm_hw_params(*handle, params) < 0)
    return -1;
  snd_pcm_hw_params_free(
      params); // 配置生效，释放参数结构体占用的堆内存

  /* --------------------------------------------------------------------------
   */
  /* 第二阶段：配置 ALSA 内核流控的软件参数 (Software Parameters) -
   * 预充水机制防线      */
  /* --------------------------------------------------------------------------
   */
  snd_pcm_sw_params_malloc(&swparams); // 为软件流控参数分配内存
  snd_pcm_sw_params_current(
      *handle, swparams); // 获取当前声卡的默认软件控制策略

  /* 预充水机制只需针对“播放端”进行干预 */
  if (stream == SND_PCM_STREAM_PLAYBACK) {
    /* 【极其关键的防撕裂机制：Start Threshold】
       如果不设置这行，默认策略是“给一帧数据就立刻开喇叭播一帧”。在冷启动瞬间，
       由于第一块数据刚到，第二块还在 DSP
       里算，声卡会瞬间把第一块播完然后立刻发生 Underrun 报错！
       设置这行，等于警告 ALSA 内核引擎：
       “在我往缓冲区里填满 3 个周期（3 * 1024 帧）的数据之前，底层的 DMA
       绝对不允许启动喇叭！”
       这样就能强制积攒出一个巨大的抗抖动水库，彻底扼杀冷启动破音。 */
    snd_pcm_sw_params_set_start_threshold(*handle, swparams,
                                          frames * 3);

    /* 设定最小唤醒水位线：只要硬件缓冲区里腾出哪怕 1 个周期
       的空闲空间， ALSA 就应该立刻唤醒被阻塞的 writei
       线程去填补数据。保证填水足够积极。 */
    snd_pcm_sw_params_set_avail_min(*handle, swparams, frames);
  }

  /* 软件策略打包完毕，下发给 ALSA 内核使其生效 */
  snd_pcm_sw_params(*handle, swparams);
  snd_pcm_sw_params_free(swparams);     // 释放资源

  return 0; // 配置大功告成，成功返回
}

Int App_create(UInt16 remoteProcId) {
  Int status;
  IHeap_Handle heap;

  memset(&Module, 0, sizeof(App_Module));
  Module.lineId = SystemCfg_LineId;
  Module.eventId = SystemCfg_EventId;
  Module.remoteProcId = remoteProcId;

  sem_init(&Module.eventQueue.semH, 0, 0);

  Notify_registerEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                       App_notifyCB, (UArg)&Module);

  do {
    status = Notify_sendEvent(Module.remoteProcId, Module.lineId,
                              Module.eventId, APP_CMD_NOP, TRUE);
    if (status == Notify_E_EVTNOTREGISTERED)
      usleep(100);
  } while (status == Notify_E_EVTNOTREGISTERED);

  /* 从多核共享空间中申请大块物理连续内存 */
  heap = (IHeap_Handle)SharedRegion_getHeap(SHARED_REGION_1);
  Module.bufferPtr = (Char *)Memory_calloc(
      heap, SHM_CTRL_SIZE + FULL_BUFFER_SIZE, 0, NULL);
  if (!Module.bufferPtr)
    return -1;

  Module.ctrl = (shm_ctrl_t *)Module.bufferPtr;
  Module.audioBase = Module.bufferPtr + SHM_CTRL_SIZE;

  block_ring_init(&Module.ctrl->tx);
  block_ring_init(&Module.ctrl->rx);
  Module.ctrl->shutdown = 0;

  return 0;
}

Int App_exec() {
  SharedRegion_SRPtr sharedBufferPtr = 0;
  pthread_t tid_record, tid_play;

  /* 握手：分两次将共享内存的高低16位指针传递给 DSP */
  sharedBufferPtr = SharedRegion_getSRPtr(Module.bufferPtr, SHARED_REGION_1);
  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_SPTR_LADDR | (sharedBufferPtr & 0xFFFF), TRUE);
  App_waitForEvent(&Module.eventQueue);

  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_SPTR_HADDR | ((sharedBufferPtr >> 16) & 0xFFFF), TRUE);
  App_waitForEvent(&Module.eventQueue);

  /* 启动双路数据流线程 */
  pthread_create(&tid_record, NULL, thread_record, NULL);
  pthread_create(&tid_play, NULL, thread_play, NULL);

  /* 阻塞主线程，保持程序运行 */
  printf(
      "\n>>> System running perfectly. Press [ENTER] to exit smoothly <<<\n");
  getchar();
  g_running = 0; /* 标志置 0，各子线程看到后会自动退出 while 循环 */
  Module.ctrl->shutdown = 1;

  /* 【核心退场机制】：强制击穿底层的 DMA 搬运与硬件阻塞。
     若不 drop，ALSA API 会死死卡在系统内核空间，连 pthread_join
     都无法将其结束。*/
  if (handle_cap)
    snd_pcm_drop(handle_cap);
  if (handle_play)
    snd_pcm_drop(handle_play);

  /* 回收线程 */
  pthread_join(tid_record, NULL);
  pthread_join(tid_play, NULL);

  /* 线程安全退出后，统一释放声卡资源 */
  if (handle_cap)
    snd_pcm_close(handle_cap);
  if (handle_play)
    snd_pcm_close(handle_play);

  /*
   * DSP 在每个音频块更新动态方向状态。
   * 退出前打印最终快照，便于确认 DSP 确实执行了运动轨迹，而不是始终停留在 A。
   */
  printf("DSP dynamic state: block=%u segment=%u wA_q15=%u wB_q15=%u\n",
         (unsigned)Module.ctrl->motion_block,
         (unsigned)Module.ctrl->motion_segment,
         (unsigned)Module.ctrl->motion_weight_a_q15,
         (unsigned)Module.ctrl->motion_weight_b_q15);

  return 0;
}

/**
 * @brief Audio recording thread (Producer): Robust data assembly engine
 *        (音频录制线程: 强壮的数据拼装引擎)
 * @param arg Unused
 * @return NULL
 */
void *thread_record(void *arg) {
  char *tx_base = Module.audioBase;
  (void)arg;

  if (setup_alsa(&handle_cap, SND_PCM_STREAM_CAPTURE) < 0) {
    g_running = 0;
    return NULL;
  }

  while (g_running) {
    UInt32 tx_write_idx;
    if (App_wait_tx_space() != 0)
      break;
    tx_write_idx = block_ring_write_slot(&Module.ctrl->tx);

    /* 防撕裂机制的核心：即使由于抖动导致 ALSA 一次给不出完整的 1024 帧，
       我们也利用 offset 将残余帧强制拼装，坚决不把残缺的碎数据发给 DSP。*/
    int frames_left = PERIOD_FRAMES;
    int offset = 0;

    while (frames_left > 0 && g_running) {
      int rc = snd_pcm_readi(handle_cap,
                             tx_base + (tx_write_idx * BLOCK_SIZE_MONO) + offset,
                             frames_left);
      if (rc < 0) { /* 捕捉到底层错误 (如 Overrun) */
        if (!g_running)
          break;
        if (rc == -EAGAIN)
          continue; /* 非阻塞警告，忽略 */

        /* 呼叫 ALSA 原生急救函数，瞬间修复底层指针与声卡状态，极大优于手写
         * prepare */
        rc = snd_pcm_recover(handle_cap, rc, 0);
        if (rc < 0)
          break; /* 声卡拔出等硬件级断绝，只能跳出 */
      } else {
        frames_left -= rc;              /* 扣除已成功获取的帧数 */
        offset += rc * BYTES_PER_REC_FRAME; /* 将写入游标后移，准备下次拼装 */
      }
    }

    if (!g_running)
      break;

    block_ring_publish(&Module.ctrl->tx);
  }

  return NULL;
}

/**
 * @brief Audio playback thread (Consumer): Strict data assembly output
 *        (音频播放线程: 同样严密的数据拼装输出)
 * @param arg Unused
 * @return NULL
 */
void *thread_play(void *arg) {
  char *rx_base = Module.audioBase + REC_HALF_SIZE;
  (void)arg;

  if (setup_alsa(&handle_play, SND_PCM_STREAM_PLAYBACK) < 0) {
    g_running = 0;
    return NULL;
  }

  while (g_running) {
    UInt32 rx_read_idx;
    if (App_wait_rx_data() != 0)
      break;
    rx_read_idx = block_ring_read_slot(&Module.ctrl->rx);

    /* 同样开启防撕裂拼装写出，保证 1024 帧全部完整塞入扬声器 */
    int frames_left = PERIOD_FRAMES;
    int offset = 0;

    while (frames_left > 0 && g_running) {
      int rc = snd_pcm_writei(handle_play,
                              rx_base + (rx_read_idx * BLOCK_SIZE_STEREO) + offset,
                              frames_left);
      if (rc < 0) { /* 捕捉到底层错误 (如 Underrun) */
        if (!g_running)
          break;
        if (rc == -EAGAIN)
          continue;

        /* 让原生内核进行底层急救复位 */
        rc = snd_pcm_recover(handle_play, rc, 0);
        if (rc < 0)
          break;
      } else {
        frames_left -= rc;
        offset += rc * BYTES_PER_PLAY_FRAME;
      }
    }

    if (!g_running)
      break;

    /* 播放完成，推进 RX.tail，归还该输出块。 */
    block_ring_release(&Module.ctrl->rx);
  }

  return NULL;
}

/**
 * @brief Host-side low-level hardware interrupt callback
 *        (Host 端底层硬件中断回调)
 * @param procId Remote processor ID
 * @param lineId Interrupt line ID
 * @param eventId Interrupt event ID
 * @param arg User argument (App_Module instance)
 * @param payload 32-bit IPC payload
 */
Void App_notifyCB(UInt16 procId, UInt16 lineId, UInt32 eventId, UArg arg,
                  UInt32 payload) {
  App_Module *module = (App_Module *)arg;
  (void)procId;
  (void)lineId;
  (void)eventId;

  if (payload == APP_CMD_NOP)
    return;

  /* 保存所有的框架级控制信息 */
  Event_Queue *q = &module->eventQueue;
  UInt next = (q->head + 1) % QUEUESIZE;
  if (next != q->tail) {
    q->queue[q->head] = payload;
    q->head = next;
    sem_post(&q->semH);
  }
}

static UInt32 App_waitForEvent(Event_Queue *eventQueue) {
  sem_wait(&eventQueue->semH);
  UInt32 event = eventQueue->queue[eventQueue->tail];
  eventQueue->tail = (eventQueue->tail + 1) % QUEUESIZE;
  return event;
}

/**
 * @brief Global resource cleanup: Complete 4-way handshake teardown
 *        (整体资源清理：彻底的四次挥手)
 * @return 0 on success
 */
Int App_delete() {
  Int status = 0;
  UInt32 event = 0;
  IHeap_Handle heap;

  /* 向 DSP 发出第一把断交剑 (SHUTDOWN 命令)，并等待 DSP 的死亡确认 (ACK) */
  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_CMD_SHUTDOWN, TRUE);
  event = App_waitForEvent(&Module.eventQueue);
  if (event != APP_CMD_SHUTDOWN_ACK)
    status = -1;

  /* 归还共享内存给 Linux 操作系统 */
  heap = (IHeap_Handle)SharedRegion_getHeap(SHARED_REGION_1);
  Memory_free(heap, Module.bufferPtr, SHM_CTRL_SIZE + FULL_BUFFER_SIZE);

  /* 注销 IPC 回调钩子，解除绑定 */
  Notify_unregisterEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                         App_notifyCB, (UArg)&Module);

  /* 摧毁所有流控设施 */
  sem_destroy(&Module.eventQueue.semH);

  return status;
}
