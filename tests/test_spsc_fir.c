#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../shared/AppCommon.h"
#include "../dsp/Hrir.h"

#define TEST_FRAMES 1024
#define TEST_BLOCKS 4
#define TEST_HIST (HRIR_LEN - 1)

static int16_t sat16_i64(int64_t acc) {
  int64_t q = acc >> 15;
  if (q > 32767)
    return 32767;
  if (q < -32768)
    return -32768;
  return (int16_t)q;
}

static void reference_fir(const int16_t *x, int x_len, const short *h,
                          int16_t *out) {
  int n, k;
  for (n = 0; n < x_len; n++) {
    int64_t acc = 0;
    for (k = 0; k < HRIR_LEN && k <= n; k++)
      acc += (int32_t)h[k] * (int32_t)x[n - k];
    out[n] = sat16_i64(acc);
  }
}

static void optimized_fir(const int16_t *x, const short *hflip,
                          int16_t *out, int16_t *inbuf) {
  int j, i;
  memcpy(&inbuf[TEST_HIST], x, TEST_FRAMES * sizeof(int16_t));
  for (j = 0; j < TEST_FRAMES; j++) {
    int64_t acc = 0;
    for (i = 0; i < HRIR_LEN; i++)
      acc += (int32_t)inbuf[j + i] * (int32_t)hflip[i];
    out[j] = sat16_i64(acc);
  }
  memcpy(inbuf, &inbuf[TEST_FRAMES], TEST_HIST * sizeof(int16_t));
}

static int test_ring(void) {
  spsc_ring_t ring;
  uint32_t value;
  int i;
  ring_init(&ring);

  for (i = 0; i < BLOCK_COUNT; i++) {
    if (ring_push(&ring, (uint32_t)i) != 0)
      return 1;
  }
  for (i = 0; i < BLOCK_COUNT; i++) {
    if (ring_pop(&ring, &value) != 0 || value != (uint32_t)i)
      return 2;
  }
  if (ring_pop(&ring, &value) == 0)
    return 3;

  for (i = 0; i < (int)RING_CAP - 1; i++) {
    if (ring_push(&ring, (uint32_t)(100 + i)) != 0)
      return 4;
  }
  if (ring_push(&ring, 999) == 0)
    return 5;
  return 0;
}

int main(void) {
  int16_t input_all[TEST_BLOCKS * TEST_FRAMES];
  int16_t expected[TEST_BLOCKS * TEST_FRAMES];
  int16_t actual[TEST_FRAMES];
  int16_t hflip[HRIR_LEN];
  int16_t inbuf[TEST_HIST + TEST_FRAMES];
  int block, i, rc;

  rc = test_ring();
  if (rc != 0) {
    fprintf(stderr, "ring test failed: %d\n", rc);
    return rc;
  }

  srand(12345);
  for (i = 0; i < TEST_BLOCKS * TEST_FRAMES; i++)
    input_all[i] = (int16_t)(rand() - 16384);
  for (i = 0; i < HRIR_LEN; i++)
    hflip[i] = hrir_L[HRIR_LEN - 1 - i];

  memset(inbuf, 0, sizeof(inbuf));
  for (block = 0; block < TEST_BLOCKS; block++) {
    const int16_t *cur = &input_all[block * TEST_FRAMES];
    reference_fir(input_all, (block + 1) * TEST_FRAMES, hrir_L, expected);
    optimized_fir(cur, hflip, actual, inbuf);
    if (memcmp(expected + block * TEST_FRAMES, actual,
               TEST_FRAMES * sizeof(int16_t)) != 0) {
      fprintf(stderr, "FIR mismatch at block %d\n", block);
      return 10 + block;
    }
  }

  puts("ring+FIR test passed");
  return 0;
}
