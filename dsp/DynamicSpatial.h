/*
 * DynamicSpatial.h
 *
 * 两方向动态空间音效的公共运动参数和等功率交叉淡化表。
 * 该头文件不依赖 TI 类型，主机测试和 DSP 固件都可以包含。
 */
#ifndef DYNAMIC_SPATIAL_H
#define DYNAMIC_SPATIAL_H

/*
 * 1024 帧 @ 44.1 kHz 约等于 23.2 ms。
 *   43 块停留约 1.00 s；
 *   43 块交叉淡化约 1.00 s。
 *
 * 完整轨迹：
 *   A 停留 -> A 到 B -> B 停留 -> B 到 A -> 循环
 */
#define SPATIAL_HOLD_BLOCKS   43u
#define SPATIAL_FADE_BLOCKS   43u
#define SPATIAL_FADE_STEPS    (SPATIAL_FADE_BLOCKS + 1u)
#define SPATIAL_CYCLE_BLOCKS  \
  (2u * SPATIAL_HOLD_BLOCKS + 2u * SPATIAL_FADE_BLOCKS)

/*
 * 当前工程的两个方向：
 *   A: L60e250a.wav / R60e250a.wav
 *   B: L-40e161a.wav / R-40e161a.wav
 *
 * DSP 代码直接使用课件提供的 Q15 头文件数组。对应 WAV 只用于离线听感
 * 和参考分析，不应与头文件数组混用。
 */

/*
 * 等功率权重，Q15：
 *   wA = cos(pi*t/2)
 *   wB = sin(pi*t/2)
 *
 * 表中每一项都近似满足 wA^2 + wB^2 = 32767^2。
 * 相比线性权重，等功率过渡在中点不会产生明显响度凹陷。
 */
static const short spatialFadeA[SPATIAL_FADE_STEPS] = {
  32767, 32745, 32680, 32570, 32418, 32222,
  31983, 31702, 31378, 31012, 30605, 30157,
  29669, 29141, 28574, 27970, 27328, 26649,
  25935, 25186, 24404, 23589, 22743, 21866,
  20960, 20026, 19066, 18080, 17070, 16037,
  14982, 13908, 12815, 11705, 10580, 9440,
  8288, 7125, 5952, 4771, 3584, 2392,
  1197, 0
};

static const short spatialFadeB[SPATIAL_FADE_STEPS] = {
  0, 1197, 2392, 3584, 4771, 5952,
  7125, 8288, 9440, 10580, 11705, 12815,
  13908, 14982, 16037, 17070, 18080, 19066,
  20026, 20960, 21866, 22743, 23589, 24404,
  25186, 25935, 26649, 27328, 27970, 28574,
  29141, 29669, 30157, 30605, 31012, 31378,
  31702, 31983, 32222, 32418, 32570, 32680,
  32745, 32767
};

#endif /* DYNAMIC_SPATIAL_H */
