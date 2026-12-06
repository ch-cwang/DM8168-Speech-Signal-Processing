# DM8168 空间音效 RPE 完整迁移工程

本工程基于 TI EZSDK 的 RPE 1.00.00.12 示例（`rpe_1_00_00_12`），
把原 `DM8168-Speech-Signal-Processing`（syslink 版）的实时动态空间音效链路迁移到 RPE 框架。
原项目不做任何修改。

## 运行时架构

```text
ALSA 单声道采集 (44.1kHz, 1024 帧)
        |
        v
   TX head/tail 无锁块环 (20 块, 单声道 2048B/块)
        |
        v
 worker 线程: 取 TX 块 -> 拷入 RPE 输入 buffer -> Rpe_process -> 拷出 RPE 输出 buffer
        |
        v
   RX head/tail 无锁块环 (20 块, 立体声 4096B/块)
        |
        v
ALSA 立体声播放 (44.1kHz, 1024 帧)
```

与原项目一致的部分：

- ALSA 实时单声道采集、立体声播放，44.1kHz、1024 帧/周期、6 周期缓冲。
- head/tail 无锁块环（`block_ring_t`，`RING_SLOTS = BLOCK_COUNT = 20`，槽位用取模）。
- 采集/处理/播放三个线程，spin 8 次后 `usleep(50us)` 的轮询策略。
- 关机流程：置 `g_running=0`、`snd_pcm_drop` 打断阻塞、join 线程、释放资源。
- 采集/播放的 `snd_pcm_recover` 错误恢复。
- DSP 端 Q15 HRTF 卷积：512 点、44.1kHz、40 位累加、末尾 `sat16` 一次恢复、系数翻转、跨块历史。
- 动态方向：A=`60e250`、B=`-40e161a`，停留和等功率淡化各约 1 秒，
  完整周期约 4 秒。

与 syslink 版不同的部分：

- 跨核通信从 syslink Notify + 共享块环，改为 RPE 的 `Rpe_process` 同步调用。
- RPE 的 I/O buffer 由 RPE 从 `SharedRegion` 分配；ARM 侧的 TX/RX 块环与 PCM 池改为 ARM 本地内存，
  DSP 不再直接访问它们（worker 负责在块环和 RPE buffer 之间拷贝）。
- 不再有 syslink 的 4 次握手、Notify 事件和共享控制块。

## DSP 端

- `tests/copycodec/sphdec1_copy.c`
  - 输入：单声道 16bit，`MININBUFSIZE = 1024 * 2 = 2048` 字节。
  - 输出：立体声 16bit 交织，`MINOUTBUFSIZE = 1024 * 2 * 2 = 4096` 字节。
  - `SPHDEC1COPY_TI_process()`：每次调用推进一个动态方向块，混合两套
    HRIR 后分别完成左右耳 512 点 Q15 卷积，输出交织立体声。
- `tests/copycodec/sphdec1_copy_ti_priv.h`
  - `SPHDEC1COPY_TI_Obj` 保存跨块输入历史、动态权重、混合 HRIR 和左右连续输出缓冲。
- `tests/copycodec/sphdec1_copy.c`
  - 使用静态且 8 字节对齐的翻转 HRIR，卷积结束后再把左右耳结果交织，
    与 SysLink 优化版的 DSP 热循环结构一致。
- `tests/copycodec/Hrir.h`、`L_40e161a.h`、`R_40e161a.h`
  - 两套 44.1kHz、512 点 Q15 左右耳 HRIR。
- `tests/copycodec/DynamicSpatial.h`
  - 动态方向停留/淡化块数和等功率 Q15 权重表。
- `tests/copycodec/Hrir.h`
  - 512 点、44.1kHz 的 Q15 HRIR 系数（来自原项目）。
- `tests/copycodec/makefile`
  - `INCDIR = .`，让 `#include "Hrir.h"` 能找到。

## ARM 端

- `tests/testcases/test1/test1.c`
  - RPE 初始化、`XDM_GETBUFINFO`、共享内存 buffer 分配、`XDM_SETDEFAULT`、`XDM_SETPARAMS`。
  - 启动采集、worker、播放三个线程。
- `tests/testcases/test1/block_ring.h`
  - head/tail 无锁块环，与原项目最新的 `block_ring_t` 设计一致。

## 编译

把本目录放到 EZSDK 的 `component-sources/rpe_1_00_00_12`（建议先备份原目录），
然后在 EZSDK 根目录执行：

```bash
cd ~/ti-ezsdk_dm816x-evm_5_05_01_04
make rpe_clean
make rpe SHELL=/bin/bash
make rpe_install
```

> `SHELL=/bin/bash` 用于绕过 dash 的 `echo -e` 问题；不要执行 `make clean`。

## DSP 编译配置

实时音频必须使用 DSP release 固件。`makerules/build_config.mk` 中设置：

```make
PROFILE_c6xdsp = release
```

debug DSP 固件默认不启用 `-O2`，512 阶双耳 FIR 的处理时间可能超过每块
23.2 ms 的预算，表现为持续 underrun。

## 运行

把 `dm81xx_c6xdsp_release.xe674`、`test1_a8host_debug.xv5T` 和 `firmware_loader`
拷到板子 NFS 目录，然后：

```bash
firmware_loader 0 dm81xx_c6xdsp_release.xe674 start
./test1_a8host_debug.xv5T
```

程序启动后开始实时采集/渲染/播放，按 Enter 退出。

## 可调参数

- `tests/testcases/test1/test1.c` 的 `PERIOD_FRAMES`（默认 1024）
- `tests/testcases/test1/block_ring.h` 的 `BLOCK_COUNT`（默认 20）
- `tests/copycodec/sphdec1_copy_ti_priv.h` 的 `SPATIAL_HRIR_LEN`（默认 512）
- 采样率 44.1kHz 目前写死在 `setup_alsa` 中，与 `Hrir.h` 一致。
