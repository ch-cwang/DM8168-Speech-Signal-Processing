# 系统设计说明（SDD）

## 1. 架构概述

系统采用非对称多核（AMP）架构。ARM Cortex-A8 运行 Linux，负责系统调度、ALSA 驱动与生命周期管理；DSP C674x 运行 SYS/BIOS，负责实时空间音效处理。PCM 数据通过 SharedRegion 共享，TX/RX 各用一组共享 `head/tail` 环同步；Notify 只处理启动、握手和关机等控制事件。

```
外部音频编解码器 (ADC/DAC)
        │  I2S / DMA
        ▼
ARM Cortex-A8 (Linux)
  main_host.c / App.c
  录制线程 · 播放线程
        │  SharedRegion + TX/RX head/tail
        ▼
共享内存 SR1
  TX ring · TX 录制区 · RX ring · RX 播放区
        ▲
        │  SharedRegion + TX/RX head/tail
DSP C674x (SYS/BIOS)
  main_dsp.c / Server.c
  无锁消费循环 + Q15 双耳 FIR
```

## 2. 模块设计

### 2.1 Host（ARM / Linux）

- `main_host.c`：SysLink 初始化、加载并启动 DSP、生命周期管理。
- `App.c`：ALSA 参数配置、录制/播放线程、无锁块索引流控。

### 2.2 DSP（SYS/BIOS）

- `main_dsp.c`：BIOS 启动、IPC 启动与核间连接。
- `Server.c`：无锁消费循环、空间音效处理、结果写回和块归还。
- `Dsp.cfg`：配置 SharedRegion、多核名称、缓存与内存映射。

### 2.3 共享内存

在 SharedRegion SR1 中申请“控制块 + TX/RX 音频区”。控制块只保存 TX 环和 RX 环的 `head/tail`，音频区从 `SHM_CTRL_SIZE` 偏移处开始。

当前阶段的 HRIR 仍使用工程默认链接位置，不启用 OCMC 或其它冷热分层段。

## 3. 内存布局与环形缓冲

| 参数 | 值 |
|------|----|
| 采样率 | 44100 Hz |
| 声道 | 采集 1，播放 2 |
| 位深 | 16 bit（S16_LE） |
| 采集/播放每帧字节数 | 2 / 4 |
| 周期帧数 `PERIOD_FRAMES` | 1024（约 23.2 ms） |
| 录音块 `BLOCK_SIZE_MONO` | 2048 字节 |
| 播放块 `BLOCK_SIZE_STEREO` | 4096 字节 |
| 块数 `BLOCK_COUNT` | 20 |
| 录音区 `REC_HALF_SIZE` | 40960 字节 |
| 播放区 `PLAY_HALF_SIZE` | 81920 字节 |
| 音频区总大小 `FULL_BUFFER_SIZE` | 122880 字节 |

TX 与 RX 各含 20 个块，通过绝对索引（0～19）在核间传递所有权。

## 4. IPC 协议

### 4.1 数据面：TX/RX 共享 head/tail

| 环 | 生产者 | 消费者 | `head` | `tail` |
|---|---|---|---|---|
| TX | ARM | DSP | ARM 写入下一录音块 | DSP 消费后归还块 |
| RX | DSP | ARM | DSP 发布下一输出块 | ARM 播放后归还块 |

`head == tail` 表示空；`head - tail == BLOCK_COUNT` 表示满。数据槽位由 `index % BLOCK_COUNT` 得到。

### 4.2 控制命令

| 命令 | 值 | 含义 |
|------|----|------|
| APP_CMD_NOP | 0x00000000 | 启动握手（心跳） |
| APP_SPTR_LADDR | 0x10000000 | 共享内存指针低 16 位 |
| APP_SPTR_HADDR | 0x20000000 | 共享内存指针高 16 位 |
| APP_SPTR_ADDR_ACK | 0x30000000 | 指针握手确认 |
| APP_CMD_SHUTDOWN | 0x40000000 | 请求退出 |
| APP_CMD_SHUTDOWN_ACK | 0x50000000 | 退出确认 |

共享内存指针通过两次 16 位传输（`APP_SPTR_LADDR` / `APP_SPTR_HADDR`）完成握手。Notify 不再承载每个 PCM 块的索引。

## 5. 数据流（约 23.2 ms 周期）

1. ARM 等待 TX 环非满，把 1024 帧写入 `tx[head]`，执行屏障后推进 `TX.head`。
2. DSP 等待 TX 非空且 RX 非满，从 `tx[tail]` 读取输入，把结果写入 `rx[head]`。
3. DSP 完成后推进 `TX.tail` 和 `RX.head`；前者归还输入块，后者发布输出块。
4. ARM 等待 RX 非空，播放 `rx[tail]`，完成后推进 `RX.tail` 归还输出块。

## 6. 线程与流控

ARM 端包含三个线程：

- Main 线程：初始化与退出控制。
- Record 线程：等待 TX 非满，写入后推进 `TX.head`。
- Play 线程：等待 RX 非空，播放后推进 `RX.tail`。

DSP 端等待 TX 有数据和 RX 有空位，处理完成后分别推进 `TX.tail`、`RX.head`。等待采用短自旋后休眠：ARM 每轮空闲休眠 50 微秒，DSP 每轮休眠 1 个 BIOS tick。

## 7. ALSA 流控与抗撕裂

- 播放启动阈值 `start_threshold = 3 × 1024`，`avail_min = 1024`。
- 读写采用偏移量（offset）拼装循环，残缺数据强制拼满 1024 帧后才发送。
- 出错时调用 `snd_pcm_recover` 恢复底层指针。

## 8. 启动与退出

### 8.1 启动

1. SysLink 加载并启动 DSP 固件。
2. 双核互发 `APP_CMD_NOP` 完成握手。
3. ARM 分配共享内存，分两次发送 32 位指针（LADDR/HADDR），DSP 逐次确认。
4. ARM 启动录制线程与播放线程，进入 20 ms 数据循环。

### 8.2 退出

1. ARM 调用 `snd_pcm_drop` 打断阻塞中的 ALSA 读写。
2. ARM 设置运行标志并调用 `snd_pcm_drop`，使录制/播放线程退出循环。
3. ARM 发送 `APP_CMD_SHUTDOWN`，DSP 收到后退出处理循环并回复 `APP_CMD_SHUTDOWN_ACK`。
4. ARM 注销 Notify 回调，释放共享内存与控制事件信号量。
