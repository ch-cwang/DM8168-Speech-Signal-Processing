# 空间音效集成与构建运行指南

本文档说明如何把空间音效处理（HRIR 卷积）集成进 DSP 固件 `Server.c`，并在 Linux 虚拟机里交叉编译、部署到开发板运行。

## 1. 概述

把第二阶段的「直通拷贝 `memcpy`」替换为「空间音效处理」：ARM 采集单声道 PCM 块，DSP 对同一共享块分别与左/右 HRIR 做流式 FIR，生成交织立体声输出。卷积采用 Q15 定点：Q15 × Q15 → Q30，C674x 的 40 位 `long` 累加，右移 15 位饱和输出。

核间数据面使用 TX/RX 两个共享 `head/tail` 环：ARM 生产 TX、DSP 消费 TX；DSP 生产 RX、ARM 消费 RX。消费者推进 `tail` 后自动归还数据块，Notify 只用于启动、握手和关机。

## 2. 涉及文件

| 文件 | 位置 | 说明 |
|------|------|------|
| `Hrir.h` | `dsp/` | HRIR 系数（L60e250a / R60e250a，Q15，各 512 点） |
| `Server.c` | `dsp/` | Q15 流式 FIR 与无锁消费循环 |
| `App.c` | `host/` | ALSA 线程与 SPSC 生产/消费逻辑 |
| `AppCommon.h` | `shared/` | TX/RX head/tail 结构、容量和控制块布局 |
| `makefile` | `dsp/` | 增加 `Server.oe674` 对 `Hrir.h` 的依赖（可选） |

## 3. 集成步骤

1. 把 `Hrir.h` 复制到 `dsp/`。
2. 用新的 `Server.c` 覆盖 `dsp/Server.c`。
3.（可选）用新的 `makefile` 覆盖 `dsp/makefile`，使修改 HRIR 系数后 `make` 能自动重编译。

## 4. 构建前准备：配置 products.mak

在项目根目录编辑 `products.mak`，把各工具链路径指向本机 TI SDK 实际安装目录：

```make
DEPOT                  = /path/to/ti-ezsdk_dm816x-evm_5_05_01_04
ALSA_INSTALL_DIR       = $(DEPOT)/linux-devkit/arm-none-linux-gnueabi/usr
DSP_PLATFORM           = ti.platforms.evmTI816X:dsp
BIOS_INSTALL_DIR       = $(DEPOT)/component-sources/...
CGT_ARM_PREFIX         = $(DEPOT)/linux-devkit/bin/arm-none-linux-gnueabi-
IPC_INSTALL_DIR        = $(DEPOT)/component-sources/ipc_...
SYSLINK_INSTALL_DIR    = $(DEPOT)/component-sources/syslink_...
CGT_C674_ELF_INSTALL_DIR = $(DEPOT)/.../ti-cgt-c6000_...
XDC_INSTALL_DIR        = $(DEPOT)/xdctools_...
```

路径以你自己的虚拟机里 TI EZSDK 的实际位置为准。

## 5. 构建

在项目根目录执行：

```bash
make clean
make            # 同时构建 host 端 app 与 dsp 端固件
make install    # 生成 install/ 目录
```

构建产物：

- `host/bin/{debug,release}/app_host`
- `dsp/bin/{debug,release}/server_dsp.xe674`

## 6. 部署与运行

把 `install/` 整个目录拷贝到开发板（ARM Linux），进入对应子目录执行：

```bash
./run.sh
```

`run.sh` 的流程是：`slaveloader` 加载 DSP 固件 `server_dsp.xe674` → 运行 `app_host DSP` → 结束后关闭 DSP。控制台出现 `System running perfectly` 即表示实时音频流已跑通，按回车触发优雅退出。

## 7. 验证

- 输入：3.5 mm Line In 接入 1 kHz 正弦波（或播放带方位感的音频）。
- 输出：耳机里应能听到被叠加了空间方位信息的立体声。
- 数值验证：本集成在 PC 上用 gcc 独立测试过，流式 FIR（带历史）与整段卷积结果逐点 0 LSB 一致。

## 8. 关键设计

- **流式 FIR + 滑动输入缓冲**：`inbuf` 的前 511 个样本来自上一块末尾，后面接当前 1024 个输入样本。每个输出点执行固定 512 点正向内积。
- **HRIR 翻转一次**：启动时把左右 HRIR 反转到 `hflip_L`/`hflip_R`，热循环全部正向读取，避免逐点反向索引。
- **Q15 定点**：`Q15 × Q15 = Q30`，使用 C674x 的 40 位 `long` 累加，最后 `>> 15` 并饱和到 16 位。
- **静态缓冲**：输入滑动窗和左右输出缓冲都使用 `static`，避免占用 SYS/BIOS Task 的 4 KB 栈。
- **无锁数据面**：TX 与 RX 各有一个共享 `head/tail`；`head` 由生产者推进，`tail` 由消费者推进。
- **轮询退避**：连续让出 CPU 8 次仍无数据时，ARM 休眠 50 微秒，DSP 休眠 1 个 BIOS tick，避免长期忙等。
- **分层范围**：当前版本不启用冷热分层，HRIR 保持默认内存位置，没有 `DATA_SECTION` 到 OCMC。

## 9. 注意事项

- **削波**：HRIR 增益可能使满幅输入产生超过 ±1.0 的输出。当前使用 `sat16` 饱和；如需降低削波概率，应在系数生成阶段统一缩放，而不是只在末端右移。
- **块长**：使用 `PERIOD_FRAMES = 1024`，44.1 kHz 下约 23.2 ms。
- **换方位**：把 `Hrir.h` 里的系数换成其它方位（如 40e045）即可改变声源方位；要做「跑步动态」需在运行时按时间切换两套系数并平滑过渡。
