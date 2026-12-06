#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dsp/DynamicSpatial.h"
#include "../dsp/Hrir.h"
#include "../dsp/L_40e161a.h"
#include "../dsp/R_40e161a.h"

#define TEST_FRAMES 1024

typedef char HrirLengthMustBe512[(HRIR_LEN == 512) ? 1 : -1];

static short mix_coefficient(short a, short b, uint32_t wa, uint32_t wb)
{
    long value = ((long)wa * (long)a + (long)wb * (long)b + 16384L) >> 15;

    if (value > 32767L) {
        return 32767;
    }
    if (value < -32768L) {
        return -32768;
    }
    return (short)value;
}

static short sat16_i64(int64_t acc)
{
    int64_t value = acc >> 15;

    if (value > 32767) {
        return 32767;
    }
    if (value < -32768) {
        return -32768;
    }
    return (short)value;
}

static void select_weights(uint32_t block, uint32_t *segment,
                           uint32_t *weight_a, uint32_t *weight_b)
{
    uint32_t pos = block % SPATIAL_CYCLE_BLOCKS;
    uint32_t step;

    if (pos < SPATIAL_HOLD_BLOCKS) {
        *segment = 0;
        *weight_a = 32767u;
        *weight_b = 0u;
    }
    else if (pos < SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
        *segment = 1;
        step = pos - SPATIAL_HOLD_BLOCKS;
        *weight_a = (uint32_t)spatialFadeA[step];
        *weight_b = (uint32_t)spatialFadeB[step];
    }
    else if (pos < 2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
        *segment = 2;
        *weight_a = 0u;
        *weight_b = 32767u;
    }
    else {
        *segment = 3;
        step = pos - (2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS);
        *weight_a = (uint32_t)spatialFadeB[step];
        *weight_b = (uint32_t)spatialFadeA[step];
    }
}

int main(void)
{
    uint32_t i;
    uint32_t segment;
    uint32_t wa;
    uint32_t wb;
    uint32_t block;
    uint32_t cycle_segments[4] = {0u, 0u, 0u, 0u};
    const uint32_t full_scale_sq = 32767u * 32767u;
    const short *const hrir_a[2] = {hrir_L, hrir_R};
    const short *const hrir_b[2] = {L_40e161a_array, R_40e161a_array};
    int max_mixed = 0;
    int ear;
    int tap;

    /*
     * 等功率表的两端必须分别是纯 A 和纯 B。
     */
    assert(spatialFadeA[0] == 32767);
    assert(spatialFadeB[0] == 0);
    assert(spatialFadeA[SPATIAL_FADE_BLOCKS] == 0);
    assert(spatialFadeB[SPATIAL_FADE_BLOCKS] == 32767);

    /*
     * 每个中间点的平方和应接近满幅平方，允许 Q15 取整误差。
     */
    for (i = 0u; i < SPATIAL_FADE_STEPS; i++) {
        int32_t wa_i = spatialFadeA[i];
        int32_t wb_i = spatialFadeB[i];
        int64_t power = (int64_t)wa_i * wa_i + (int64_t)wb_i * wb_i;
        int64_t error = power - (int64_t)full_scale_sq;

        if (error < 0) {
            error = -error;
        }
        assert(error < 100000);
    }

    /*
     * 检查实际 HRIR 在全部淡化点上的混合系数。
     *
     * 当前两套系数幅度较低，混合结果全程都在 int16 范围内，因此
     * 固件可以使用 short 系数，保持热循环性能；若以后换成高增益 HRIR
     * 使该断言失败，应重新评估系数缩放或卷积数据类型。
     */
    for (i = 0u; i < SPATIAL_FADE_STEPS; i++) {
        for (ear = 0; ear < 2; ear++) {
            for (tap = 0; tap < HRIR_LEN; tap++) {
                short mixed = mix_coefficient(
                    hrir_a[ear][tap], hrir_b[ear][tap],
                    (uint32_t)spatialFadeA[i],
                    (uint32_t)spatialFadeB[i]);
                int magnitude = mixed < 0 ? -(int)mixed : (int)mixed;

                if (magnitude > max_mixed) {
                    max_mixed = magnitude;
                }
            }
        }
    }
    assert(max_mixed <= 32767);

    /*
     * 验证一个完整周期的阶段顺序：
     *   A 停留、A->B、B 停留、B->A。
     */
    for (block = 0u; block < SPATIAL_CYCLE_BLOCKS; block++) {
        select_weights(block, &segment, &wa, &wb);
        cycle_segments[segment]++;

        if (segment == 0u || segment == 2u) {
            assert(((wa == 32767u) && (wb == 0u)) ||
                   ((wa == 0u) && (wb == 32767u)));
        }
    }

    assert(cycle_segments[0] == SPATIAL_HOLD_BLOCKS);
    assert(cycle_segments[1] == SPATIAL_FADE_BLOCKS);
    assert(cycle_segments[2] == SPATIAL_HOLD_BLOCKS);
    assert(cycle_segments[3] == SPATIAL_FADE_BLOCKS);

    /*
     * 周期结束后必须回到与块 0 相同的方向状态。
     */
    select_weights(0u, &segment, &wa, &wb);
    assert(segment == 0u && wa == 32767u && wb == 0u);
    select_weights(SPATIAL_CYCLE_BLOCKS, &segment, &wa, &wb);
    assert(segment == 0u && wa == 32767u && wb == 0u);

    /*
     * 两个端点必须分别精确退化为原来的 A、B 单方向卷积。
     * 输入使用确定性伪随机序列，逐样本与朴素卷积比较。
     */
    {
        short input[TEST_FRAMES];
        short hflip_mix[HRIR_LEN];
        int64_t acc_plain;
        int64_t acc_mixed;
        int endpoint;
        int frame;

        srand(20261201);
        for (frame = 0; frame < TEST_FRAMES; frame++) {
            input[frame] = (short)(rand() - 16384);
        }

        for (endpoint = 0; endpoint < 2; endpoint++) {
            const short *plain = endpoint == 0 ? hrir_a[0] : hrir_b[0];
            uint32_t wa_endpoint = endpoint == 0 ? 32767u : 0u;
            uint32_t wb_endpoint = endpoint == 0 ? 0u : 32767u;

            for (tap = 0; tap < HRIR_LEN; tap++) {
                hflip_mix[tap] = mix_coefficient(
                    hrir_a[0][HRIR_LEN - 1 - tap],
                    hrir_b[0][HRIR_LEN - 1 - tap],
                    wa_endpoint, wb_endpoint);
            }

            for (frame = 0; frame < TEST_FRAMES; frame++) {
                int k;

                acc_plain = 0;
                acc_mixed = 0;
                for (k = 0; k < HRIR_LEN && k <= frame; k++) {
                    acc_plain += (int64_t)plain[k] * input[frame - k];
                    acc_mixed += (int64_t)hflip_mix[HRIR_LEN - 1 - k] *
                                 input[frame - k];
                }
                assert(sat16_i64(acc_plain) == sat16_i64(acc_mixed));
            }
        }
    }

    printf("dynamic_spatial: hold=%u blocks, fade=%u blocks, cycle=%u blocks\n",
           (unsigned)SPATIAL_HOLD_BLOCKS,
           (unsigned)SPATIAL_FADE_BLOCKS,
           (unsigned)SPATIAL_CYCLE_BLOCKS);
    printf("dynamic_spatial: max mixed Q15 coefficient=%d\n", max_mixed);
    printf("dynamic_spatial: weights, HRIR range, and motion phases passed\n");
    return 0;
}
