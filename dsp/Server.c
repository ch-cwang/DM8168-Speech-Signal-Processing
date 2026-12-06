#define Registry_CURDESC Test__Desc
#define MODULE_NAME "Server"

#include <xdc/std.h>
#include <string.h>
#include <ti/ipc/Notify.h>
#include <ti/ipc/SharedRegion.h>
#include <ti/sysbios/BIOS.h>
#include <ti/sysbios/knl/Semaphore.h>
#include <ti/sysbios/knl/Task.h>
#include <xdc/runtime/Assert.h>
#include <xdc/runtime/Diags.h>
#include <xdc/runtime/Log.h>
#include <xdc/runtime/Registry.h>

#include "../shared/AppCommon.h"
#include "../shared/SystemCfg.h"
#include "Server.h"
#include "Hrir.h"
#include "DynamicSpatial.h"
#include "L_40e161a.h"
#include "R_40e161a.h"

#define QUEUESIZE 8
#define HRIR_HIST (HRIR_LEN - 1)

/**
 * @brief Control command queue (Receives non-business commands like Shutdown from Host)
 *        (控制命令专用队列，用于接收 Host 发来的非业务类指令)
 */
typedef struct {
  UInt32 queue[QUEUESIZE];
  UInt head;
  UInt tail;
  Semaphore_Struct semObj;
  Semaphore_Handle semH;
} Event_Queue;

/**
 * @brief DSP core global context structure
 *        (DSP 核心全局上下文结构体)
 */
typedef struct {
  Event_Queue eventQueue;
  UInt16 remoteProcId;
  UInt16 lineId;
  UInt32 eventId;
} Server_Module;

Registry_Desc Registry_CURDESC;
static Int Module_curInit = 0;
static Server_Module Module;

/* 全局运行标志位，设为 0 时，DSP 主任务将跳出死循环，走向正常释放流程 */
static volatile Int g_running = 1;

/* ===================== 空间音效处理（Q15 定点 + 流式 FIR） ===================== */

/*
 * inbuf 的前 HRIR_HIST 个样本来自上一块末尾，后面接当前块。
 * 这样每个输出点都执行固定 512 点正向内积，避免逐点拆成“当前块/历史”
 * 两个长度变化的循环。
 */
#pragma DATA_ALIGN(inbuf, 8)
static short inbuf[HRIR_HIST + PERIOD_FRAMES];

#pragma DATA_ALIGN(hflip_L, 8)
static short hflip_L[HRIR_LEN];
#pragma DATA_ALIGN(hflip_R, 8)
static short hflip_R[HRIR_LEN];

/*
 * 第二方向使用课件新增的 L/R_40e161a 头文件。
 * 两套方向都预先翻转到流式卷积所需的顺序。
 */
#pragma DATA_ALIGN(hflip_L_B, 8)
static short hflip_L_B[HRIR_LEN];
#pragma DATA_ALIGN(hflip_R_B, 8)
static short hflip_R_B[HRIR_LEN];

/*
 * 块级混合后的 HRIR。
 *
 * 两套现用 HRIR 在全部淡化权重下都落在 int16 范围内，因此最终仍用
 * short 保存，保持与原固定方向卷积相同的乘加速度。混合函数仍执行饱和，
 * 以后更换增益更高的 HRIR 时不会发生静默回绕。
 */
#pragma DATA_ALIGN(hrirMix_L, 8)
static short hrirMix_L[HRIR_LEN];
#pragma DATA_ALIGN(hrirMix_R, 8)
static short hrirMix_R[HRIR_LEN];

#pragma DATA_ALIGN(out_L, 8)
static short out_L[PERIOD_FRAMES];
#pragma DATA_ALIGN(out_R, 8)
static short out_R[PERIOD_FRAMES];

static int spatial_ready = 0;
static UInt32 spatial_block_index = 0;
static UInt32 spatial_segment = 0;
static UInt32 spatial_weight_a = 32767u;
static UInt32 spatial_weight_b = 0u;
static UInt32 last_mix_weight_a = 0xFFFFFFFFu;
static UInt32 last_mix_weight_b = 0xFFFFFFFFu;

/* C674x 的 long 为 40 位，可安全容纳 512 阶 Q15 乘积累加。 */
static short sat16(long acc) {
  long q = acc >> 15;
  if (q > 32767)
    return 32767;
  if (q < -32768)
    return -32768;
  return (short)q;
}

/* 把四舍五入后的 Q15 HRIR 系数饱和到 short，避免头部溢出回绕。 */
static short sat_q15_coefficient(long q15) {
  if (q15 > 32767)
    return 32767;
  if (q15 < -32768)
    return -32768;
  return (short)q15;
}

static void spatial_init(void) {
  int i;
  for (i = 0; i < HRIR_LEN; i++) {
    hflip_L[i] = hrir_L[HRIR_LEN - 1 - i];
    hflip_R[i] = hrir_R[HRIR_LEN - 1 - i];
    hflip_L_B[i] = L_40e161a_array[HRIR_LEN - 1 - i];
    hflip_R_B[i] = R_40e161a_array[HRIR_LEN - 1 - i];
  }
  memset(inbuf, 0, sizeof(inbuf));
  spatial_block_index = 0;
  spatial_segment = 0;
  spatial_weight_a = 32767u;
  spatial_weight_b = 0u;
  last_mix_weight_a = 0xFFFFFFFFu;
  last_mix_weight_b = 0xFFFFFFFFu;
  spatial_ready = 1;
}

/*
 * 根据当前 DSP 已处理块数选择动态方向权重。
 *
 * 时间轴由 DSP 音频块计数决定，不使用 ARM 的系统时钟，因此方向变化与
 * PCM 块始终同步。一个块内权重保持不变，权重只在块边界更新。
 */
static void spatial_update_weights(void) {
  UInt32 pos = spatial_block_index % SPATIAL_CYCLE_BLOCKS;
  UInt32 step;

  if (pos < SPATIAL_HOLD_BLOCKS) {
    /* 阶段 0：停留在方向 A。 */
    spatial_segment = 0;
    spatial_weight_a = 32767u;
    spatial_weight_b = 0u;
  }
  else if (pos < SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
    /* 阶段 1：A -> B，权重从 A 主导渐变到 B 主导。 */
    spatial_segment = 1;
    step = pos - SPATIAL_HOLD_BLOCKS;
    spatial_weight_a = (UInt32)spatialFadeA[step];
    spatial_weight_b = (UInt32)spatialFadeB[step];
  }
  else if (pos < 2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
    /* 阶段 2：停留在方向 B。 */
    spatial_segment = 2;
    spatial_weight_a = 0u;
    spatial_weight_b = 32767u;
  }
  else {
    /* 阶段 3：B -> A，反向使用同一张等功率表。 */
    spatial_segment = 3;
    step = pos - (2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS);
    spatial_weight_a = (UInt32)spatialFadeB[step];
    spatial_weight_b = (UInt32)spatialFadeA[step];
  }
}

/*
 * 将两方向 HRIR 按当前 Q15 权重合并：
 *
 *   hMix = (wA*hA + wB*hB) >> 15
 *
 * 因为卷积是线性运算，这与先分别卷积、再对两路输出做交叉淡化等价，
 * 但只进行一次双耳卷积，适合 DSP 实时预算。
 */
static void spatial_update_hrir_mix(void) {
  int i;

  if ((spatial_weight_a == last_mix_weight_a) &&
      (spatial_weight_b == last_mix_weight_b)) {
    return;
  }

  for (i = 0; i < HRIR_LEN; i++) {
    long accL = (long)spatial_weight_a * (long)hflip_L[i] +
                (long)spatial_weight_b * (long)hflip_L_B[i];
    long accR = (long)spatial_weight_a * (long)hflip_R[i] +
                (long)spatial_weight_b * (long)hflip_R_B[i];

    hrirMix_L[i] = sat_q15_coefficient((accL + 16384L) >> 15);
    hrirMix_R[i] = sat_q15_coefficient((accR + 16384L) >> 15);
  }

  last_mix_weight_a = spatial_weight_a;
  last_mix_weight_b = spatial_weight_b;
}

/*
 * 单声道输入分别与左右耳 HRIR 做流式卷积，并输出交织立体声。
 */
static void process_spatial(const short *in, short *out, shm_ctrl_t *ctrl) {
  int j, i;

  if (!spatial_ready)
    spatial_init();

  /* 权重只在块边界更新；同一块内使用固定 HRIR 完成卷积。 */
  spatial_update_weights();
  spatial_update_hrir_mix();

  /* 将当前方向阶段和 Q15 权重发布到共享控制块，便于 ARM 观测。 */
  ctrl->motion_block = spatial_block_index;
  ctrl->motion_segment = spatial_segment;
  ctrl->motion_weight_a_q15 = spatial_weight_a;
  ctrl->motion_weight_b_q15 = spatial_weight_b;

  memcpy(&inbuf[HRIR_HIST], in, PERIOD_FRAMES * sizeof(short));

  for (j = 0; j < PERIOD_FRAMES; j++) {
    long accL = 0;
    long accR = 0;

#if HRIR_LEN == 512
#pragma MUST_ITERATE(512, 512, 8)
#endif
#pragma UNROLL(4)
    for (i = 0; i < HRIR_LEN; i++) {
      int x = (int)inbuf[j + i];
      accL += (long)x * (long)hrirMix_L[i];
      accR += (long)x * (long)hrirMix_R[i];
    }

    out_L[j] = sat16(accL);
    out_R[j] = sat16(accR);
  }

  for (j = 0; j < PERIOD_FRAMES; j++) {
    out[2 * j] = out_L[j];
    out[2 * j + 1] = out_R[j];
  }

  /* 固化本块末尾，作为下一块的历史。 */
  memcpy(inbuf, &inbuf[PERIOD_FRAMES], HRIR_HIST * sizeof(short));

  /*
   * 处理完当前块后推进运动时间轴。
   * 因此每次方向变化都严格发生在下一个完整音频块的开始处。
   */
  spatial_block_index++;
}

/* ============================================================================= */

static UInt32 Server_waitForEvent(Event_Queue *eventQueue);
static Void Server_notifyCB(UInt16 procId, UInt16 lineId, UInt32 eventId,
                            UArg arg, UInt32 payload);

static int Server_wait_buffers(shm_ctrl_t *ctrl) {
  UInt32 spins = 0;
  while (g_running && !ctrl->shutdown) {
    if (!block_ring_empty(&ctrl->tx) && !block_ring_full(&ctrl->rx))
      return 0;

    if (++spins < POLL_SPIN_LIMIT) {
      Task_yield();
    } else {
      Task_sleep(DSP_POLL_SLEEP_TICKS);
      spins = 0;
    }
  }
  return -1;
}

/**
 * @brief Module lifecycle: Called by bootloader (main_dsp.c) during init/exit
 *        (模块生命周期：供主机引导程序在启动和退出时调用)
 */
Void Server_init(Void) {
  if (Module_curInit++ != 0)
    return;
  Registry_addModule(&Registry_CURDESC, MODULE_NAME);
}

Void Server_exit(Void) {
  if (Module_curInit-- != 1)
    return;
}

/**
 * @brief DSP resource creation and initialization
 *        (DSP 资源创建与初始化)
 * @param remoteProcId Host processor ID
 * @return 0 on success
 */
Int Server_create(UInt16 remoteProcId) {
  Int status = 0;
  Semaphore_Params semParams;

  memset(&Module, 0, sizeof(Server_Module));
  Module.lineId = SystemCfg_LineId;
  Module.eventId = SystemCfg_EventId;
  Module.remoteProcId = remoteProcId;

  /* 初始化计数型信号量 */
  Semaphore_Params_init(&semParams);
  semParams.mode = Semaphore_Mode_COUNTING;

  Semaphore_construct(&Module.eventQueue.semObj, 0, &semParams);
  Module.eventQueue.semH = Semaphore_handle(&Module.eventQueue.semObj);

  /* 注册 IPC 中断回调，并不断尝试与 Host 握手，直到 Host 响应 NOP */
  Notify_registerEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                       Server_notifyCB, (UArg)&Module);
  do {
    status = Notify_sendEvent(Module.remoteProcId, Module.lineId,
                              Module.eventId, APP_CMD_NOP, TRUE);
    if (status == Notify_E_EVTNOTREGISTERED)
      Task_sleep(100);
  } while (status == Notify_E_EVTNOTREGISTERED);

  return 0;
}

/**
 * @brief DSP audio processing main loop (Runs in SYS/BIOS Task)
 *        (DSP 音频处理主循环，跑在 SYS/BIOS 的 Task 中)
 * @return 0 on exit
 */
Int Server_exec() {
  SharedRegion_SRPtr sharedBufferPtr = 0;
  UInt32 event;
  shm_ctrl_t *ctrl;
  Char *tx_base;
  Char *rx_base;

  /* 分两次接收 Host 传来的 32 位共享内存指针 (高16位和低16位拼接) */
  event = Server_waitForEvent(&Module.eventQueue);
  sharedBufferPtr = event & APP_SPTR_MASK;
  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_SPTR_ADDR_ACK, TRUE);

  event = Server_waitForEvent(&Module.eventQueue);
  sharedBufferPtr = ((event & APP_SPTR_MASK) << 16) | sharedBufferPtr;
  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_SPTR_ADDR_ACK, TRUE);

  /* SR1 起始位置是控制块，音频区紧跟其后。 */
  ctrl = (shm_ctrl_t *)SharedRegion_getPtr(sharedBufferPtr);
  tx_base = (Char *)ctrl + SHM_CTRL_SIZE;
  rx_base = tx_base + REC_HALF_SIZE; /* 播放区在录音区之后 */

  /* 只要未收到关机命令，就一直循环处理 */
  while (g_running) {
    UInt32 active_rx_idx;
    UInt32 active_tx_idx;
    char *read_ptr;
    char *write_ptr;

    if (Server_wait_buffers(ctrl) != 0)
      break;

    active_rx_idx = block_ring_read_slot(&ctrl->tx);
    active_tx_idx = block_ring_write_slot(&ctrl->rx);
    read_ptr = tx_base + (active_rx_idx * BLOCK_SIZE_MONO);
    write_ptr = rx_base + (active_tx_idx * BLOCK_SIZE_STEREO);
    process_spatial((short *)read_ptr, (short *)write_ptr, ctrl);

    /* TX 数据已被读走，RX 结果已经写完。 */
    block_ring_release(&ctrl->tx);
    block_ring_publish(&ctrl->rx);
  }

  return 0;
}

/**
 * @brief Low-level hardware interrupt callback (Strict execution context, no blocking allowed!)
 *        (底层硬件中断回调函数，极其严苛的执行环境，绝不能包含任何阻塞逻辑)
 * @param procId Remote processor ID
 * @param lineId Interrupt line ID
 * @param eventId Interrupt event ID
 * @param arg User argument (Server_Module instance)
 * @param payload 32-bit IPC payload
 */
Void Server_notifyCB(UInt16 procId, UInt16 lineId, UInt32 eventId, UArg arg,
                     UInt32 payload) {
  Server_Module *module = (Server_Module *)arg;
  (void)procId;
  (void)lineId;
  (void)eventId;

  if (payload == APP_CMD_SHUTDOWN) {
    g_running = 0;
  }

  /* 过滤心跳包 */
  if (payload == APP_CMD_NOP)
    return;

  /* 将非数据类的控制事件存入控制队列 */
  Event_Queue *q = &module->eventQueue;
  UInt next = (q->head + 1) % QUEUESIZE;
  if (next != q->tail) {
    q->queue[q->head] = payload;
    q->head = next;
    Semaphore_post(q->semH);
  }
}

static UInt32 Server_waitForEvent(Event_Queue *eventQueue) {
  Semaphore_pend(eventQueue->semH, BIOS_WAIT_FOREVER);
  UInt32 event = eventQueue->queue[eventQueue->tail];
  eventQueue->tail = (eventQueue->tail + 1) % QUEUESIZE;
  return event;
}

/**
 * @brief DSP resource destruction and reclamation (Executed after main loop exits)
 *        (DSP 资源销毁与回收，主任务退出循环后才会执行到这里)
 * @return 0 on success
 */
Int Server_delete() {
  Int status = 0;
  UInt32 event;

  /* 从控制队列中取出刚才漏下来的 SHUTDOWN 命令 */
  event = Server_waitForEvent(&Module.eventQueue);
  if (event >= APP_E_FAILURE)
    return -1;

  /* 发送关机 ACK 确认，完成完美闭环的四次挥手 */
  Notify_sendEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                   APP_CMD_SHUTDOWN_ACK, TRUE);
  Notify_unregisterEvent(Module.remoteProcId, Module.lineId, Module.eventId,
                         Server_notifyCB, (UArg)&Module);

  /* 彻底粉碎所有信号量，归还 BIOS 内存 */
  Semaphore_destruct(&Module.eventQueue.semObj);

  return status;
}
