/* 
 * Copyright (c) 2011, Texas Instruments Incorporated
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * *  Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *
 * *  Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * *  Neither the name of Texas Instruments Incorporated nor the names of
 *    its contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
 * EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 * 
 */
/*
 *  ======== sphdec1_copy.c ========
 *  Speech decoder "copy" algorithm, PCM codec family.
 *
 *  This file contains an implementation of the ISPHDEC1 interface
 *  defined by XDM.
 */
#include <xdc/std.h>
#include <string.h>

#include <ti/xdais/dm/isphdec1.h>
#include <ti/xdais/dm/ispeech1_pcm.h>

#ifdef __TI_COMPILER_VERSION__
/* XDAIS Rule 13 - this #pragma should only apply to TI codegen */
#pragma CODE_SECTION(SPHDEC1COPY_TI_control, ".text:algControl")
#pragma CODE_SECTION(SPHDEC1COPY_TI_process, ".text:algProcess")
#pragma CODE_SECTION(SPHDEC1COPY_TI_initObj, ".text:algInit")
#pragma CODE_SECTION(SPHDEC1COPY_TI_free,    ".text:algFree")
#pragma CODE_SECTION(SPHDEC1COPY_TI_alloc,   ".text:algAlloc")
#endif

#include "sphdec1_copy_ti.h"
#include "sphdec1_copy_ti_priv.h"
#include "Hrir.h"
#include "DynamicSpatial.h"
#include "L_40e161a.h"
#include "R_40e161a.h"

#pragma DATA_ALIGN(hflip_L, 8)
static short hflip_L[SPATIAL_HRIR_LEN];

#pragma DATA_ALIGN(hflip_R, 8)
static short hflip_R[SPATIAL_HRIR_LEN];

#pragma DATA_ALIGN(hflip_L_B, 8)
static short hflip_L_B[SPATIAL_HRIR_LEN];

#pragma DATA_ALIGN(hflip_R_B, 8)
static short hflip_R_B[SPATIAL_HRIR_LEN];

/* TODO, need to autogenerate this */
#define VERSIONSTRING "1.00.00.00"

/* buffer definitions */
#define MININBUFS       1
#define MINOUTBUFS      1
#define MININBUFSIZE    (SPATIAL_BLOCK_FRAMES * 2)       /* 单声道 16bit */
#define MINOUTBUFSIZE   (SPATIAL_BLOCK_FRAMES * 2 * 2)   /* 立体声 16bit */

#define IALGFXNS  \
    &SPHDEC1COPY_TI_IALG,       /* module ID */                         \
    NULL,                       /* activate */                          \
    SPHDEC1COPY_TI_alloc,       /* alloc */                             \
    NULL,                       /* control (NULL => no control ops) */  \
    NULL,                       /* deactivate */                        \
    SPHDEC1COPY_TI_free,        /* free */                              \
    SPHDEC1COPY_TI_initObj,     /* init */                              \
    NULL,                       /* moved */                             \
    NULL                        /* numAlloc (NULL => IALG_MAXMEMRECS) */

/*
 *  ======== SPHDEC1COPY_TI_ISPHDECCOPY ========
 *  This structure defines TI's implementation of the ISPHDEC1 interface
 *  for the SPHDEC1COPY_TI module.
 */
ISPHDEC1_Fxns SPHDEC1COPY_TI_ISPHDEC1COPY = { /* module_vendor_interface */
    {IALGFXNS},
    SPHDEC1COPY_TI_process,
    SPHDEC1COPY_TI_control,
};

/*
 *  ======== SPHDEC1COPY_TI_IALG ========
 *  This structure defines TI's implementation of the IALG interface
 *  for the SPHDEC1COPY_TI module.
 */
#ifdef __TI_COMPILER_VERSION__
/* satisfy XDAIS symbol requirement without any overhead */
#if defined(__TI_ELFABI__) || defined(__TI_EABI_SUPPORT__)

/* Symbol doesn't have any leading underscores */
asm("SPHDEC1COPY_TI_IALG .set SPHDEC1COPY_TI_ISPHDEC1COPY");

#else

/* Symbol has a single leading underscore */
asm("_SPHDEC1COPY_TI_IALG .set _SPHDEC1COPY_TI_ISPHDEC1COPY");

#endif
#else

/*
 *  We duplicate the structure here to allow this code to be compiled and
 *  run using non-TI toolchains at the expense of unnecessary data space
 *  consumed by the definition below.
 */
IALG_Fxns SPHDEC1COPY_TI_IALG = {      /* module_vendor_interface */
    IALGFXNS
};

#endif

ISPHDEC1_Params SPHDEC1COPY_TI_PARAMS = {
    sizeof(ISPHDEC1_Params),
    ISPEECH1_PCM_COMPAND_DEFAULT,
    0,                              /* packingType is a don't care for PCM */
    0,                              /* codecSelect is a don't care for PCM */
    0,                              /* bitRate is a don't care for PCM */
    0,                              /* reserved */
    NULL
};

/*
 *  ======== SPHDEC1COPY_TI_alloc ========
 *  Return a table of memory descriptors that describe the memory needed
 *  to construct our object.
 */
/* ARGSUSED - this line tells the TI compiler not to warn about unused args. */
Int SPHDEC1COPY_TI_alloc(const IALG_Params *algParams,
    IALG_Fxns **pf, IALG_MemRec memTab[])
{
    /* Request memory for my object */
    memTab[0].size = sizeof(SPHDEC1COPY_TI_Obj);
    memTab[0].alignment = 8;
    memTab[0].space = IALG_EXTERNAL;
    memTab[0].attrs = IALG_PERSIST;

    return (1);
}


/*
 *  ======== SPHDEC1COPY_TI_free ========
 *  Return a table of memory pointers that should be freed.  Note
 *  that this should include *all* memory requested in the
 *  alloc operation above.
 */
/* ARGSUSED - this line tells the TI compiler not to warn about unused args. */
Int SPHDEC1COPY_TI_free(IALG_Handle handle, IALG_MemRec memTab[])
{
    /*
     * Because our internal object size doesn't depend on create
     * params, we can just leverage the algAlloc() call with default
     * (NULL) create params.
     */
    return(SPHDEC1COPY_TI_alloc(NULL, NULL, memTab));
}


/*
 *  ======== SPHDEC1COPY_TI_initObj ========
 *  Initialize the memory allocated on our behalf (including our object).
 */
/* ARGSUSED - this line tells the TI compiler not to warn about unused args. */
Int SPHDEC1COPY_TI_initObj(IALG_Handle handle, const IALG_MemRec memTab[],
    IALG_Handle parent, const IALG_Params *algParams)
{
    SPHDEC1COPY_TI_Obj *obj = (SPHDEC1COPY_TI_Obj *)handle;
    const ISPHDEC1_Params *params = (ISPHDEC1_Params *)algParams;
    int i;

    /*
     * In lieu of XDM defined default params, use our codec-specific ones.
     * Note that these default values _should_ be documented in your algorithm
     * documentation so users know what to expect.
     */
    if (params == NULL) {
        params = &SPHDEC1COPY_TI_PARAMS;
    }

    obj->compandingLaw = params->compandingLaw;
    obj->packingType = params->packingType;
    obj->codecSelection = params->codecSelection;
    obj->postFilter = ISPEECH1_POSTFILTER_DEFAULT;
    obj->bitRate = params->bitRate;

    /* 初始化空间音效状态：历史清零，HRIR 翻转 */
    memset(obj->inbuf, 0, sizeof(obj->inbuf));
    memset(obj->hrirMix_L, 0, sizeof(obj->hrirMix_L));
    memset(obj->hrirMix_R, 0, sizeof(obj->hrirMix_R));
    memset(obj->outL, 0, sizeof(obj->outL));
    memset(obj->outR, 0, sizeof(obj->outR));
#if defined(__TI_COMPILER_VERSION__) && SPATIAL_HRIR_LEN == 512
#pragma MUST_ITERATE(512, 512, 8)
#pragma UNROLL(4)
#endif
    for (i = 0; i < SPATIAL_HRIR_LEN; i++) {
        hflip_L[i] = hrir_L[SPATIAL_HRIR_LEN - 1 - i];
        hflip_R[i] = hrir_R[SPATIAL_HRIR_LEN - 1 - i];
        hflip_L_B[i] =
            L_40e161a_array[SPATIAL_HRIR_LEN - 1 - i];
        hflip_R_B[i] =
            R_40e161a_array[SPATIAL_HRIR_LEN - 1 - i];
    }
    obj->spatialBlockIndex = 0u;
    obj->spatialSegment = 0u;
    obj->spatialWeightA = 32767u;
    obj->spatialWeightB = 0u;
    obj->lastMixWeightA = 0xFFFFFFFFu;
    obj->lastMixWeightB = 0xFFFFFFFFu;

    return (IALG_EOK);
}

/* Q30 -> Q15 饱和截断；C674x 的 long 为 40 位，可容纳 512 阶累加 */
static short sat16(long acc) {
    long q = acc >> 15;
    if (q > 32767)
        return 32767;
    if (q < -32768)
        return -32768;
    return (short)q;
}

static short sat_q15_coefficient(long q15)
{
    if (q15 > 32767L)
        return 32767;
    if (q15 < -32768L)
        return -32768;
    return (short)q15;
}

/*
 * 方向 A/B 的块级运动时间轴。一次 Rpe_process() 对应一个 1024 帧块：
 *   A 停留 43 块 -> A 到 B 淡化 43 块
 *   -> B 停留 43 块 -> B 到 A 淡化 43 块 -> 循环
 */
static void update_motion_weights(SPHDEC1COPY_TI_Obj *obj)
{
    unsigned int pos = obj->spatialBlockIndex % SPATIAL_CYCLE_BLOCKS;
    unsigned int step;

    if (pos < SPATIAL_HOLD_BLOCKS) {
        obj->spatialSegment = 0u;
        obj->spatialWeightA = 32767u;
        obj->spatialWeightB = 0u;
    }
    else if (pos < SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
        obj->spatialSegment = 1u;
        step = pos - SPATIAL_HOLD_BLOCKS;
        obj->spatialWeightA = (unsigned int)spatialFadeA[step];
        obj->spatialWeightB = (unsigned int)spatialFadeB[step];
    }
    else if (pos < 2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS) {
        obj->spatialSegment = 2u;
        obj->spatialWeightA = 0u;
        obj->spatialWeightB = 32767u;
    }
    else {
        obj->spatialSegment = 3u;
        step = pos - (2u * SPATIAL_HOLD_BLOCKS + SPATIAL_FADE_BLOCKS);
        obj->spatialWeightA = (unsigned int)spatialFadeB[step];
        obj->spatialWeightB = (unsigned int)spatialFadeA[step];
    }
}

/*
 * 因为卷积是线性运算，两套方向先混合成一个滤波器：
 *
 *   hMix = (wA*hA + wB*hB) >> 15
 *
 * 这样动态空间音效每次 Rpe_process() 仍只需一次双耳 FIR。
 */
static void update_hrir_mix(SPHDEC1COPY_TI_Obj *obj)
{
    int i;

    if ((obj->spatialWeightA == obj->lastMixWeightA) &&
            (obj->spatialWeightB == obj->lastMixWeightB)) {
        return;
    }

#if defined(__TI_COMPILER_VERSION__) && SPATIAL_HRIR_LEN == 512
#pragma MUST_ITERATE(512, 512, 8)
#pragma UNROLL(4)
#endif
    for (i = 0; i < SPATIAL_HRIR_LEN; i++) {
        long accL = (long)obj->spatialWeightA * (long)hflip_L[i] +
                    (long)obj->spatialWeightB * (long)hflip_L_B[i];
        long accR = (long)obj->spatialWeightA * (long)hflip_R[i] +
                    (long)obj->spatialWeightB * (long)hflip_R_B[i];

        obj->hrirMix_L[i] =
            sat_q15_coefficient((accL + 16384L) >> 15);
        obj->hrirMix_R[i] =
            sat_q15_coefficient((accR + 16384L) >> 15);
    }

    obj->lastMixWeightA = obj->spatialWeightA;
    obj->lastMixWeightB = obj->spatialWeightB;
}


/*
 *  ======== SPHDEC1COPY_TI_process ========
 */
/* ARGSUSED - this line tells the TI compiler not to warn about unused args. */
XDAS_Int32 SPHDEC1COPY_TI_process(ISPHDEC1_Handle h,
    XDM1_SingleBufDesc *inBuf, XDM1_SingleBufDesc *outBuf,
    ISPHDEC1_InArgs *inArgs, ISPHDEC1_OutArgs *outArgs)
{
    XDAS_Int32 numInBytes;
    SPHDEC1COPY_TI_Obj *obj = (SPHDEC1COPY_TI_Obj *)h;
    const short *in = (const short *)inBuf->buf;
    short *out = (short *)outBuf->buf;
    const short *xwin = obj->inbuf;
    const short *hmixL;
    const short *hmixR;
    short *outL = obj->outL;
    short *outR = obj->outR;
    int frames, j, i;

    /* validate arguments - this codec only supports "base" XDM. */
    if ((inArgs->size != sizeof(*inArgs)) ||
            (outArgs->size != sizeof(*outArgs))) {
        XDM_SETUNSUPPORTEDPARAM(outArgs->extendedError);

        return (ISPHDEC1_EUNSUPPORTED);
    }

    /*
     * The number of bytes we can consume is the lesser of the specified
     * number of bytes to decode (inBuf->bufSize) and the size of the
     * buffer that will contain the output (outBuf->bufSize).
     */
    numInBytes = (inBuf->bufSize <= outBuf->bufSize) ?
            inBuf->bufSize : outBuf->bufSize;

    /* 单声道 16bit，每帧 2 字节 */
    frames = (int)(numInBytes / (int)sizeof(short));
    if (frames > SPATIAL_BLOCK_FRAMES)
        frames = SPATIAL_BLOCK_FRAMES;

    update_motion_weights(obj);
    update_hrir_mix(obj);
    hmixL = obj->hrirMix_L;
    hmixR = obj->hrirMix_R;

    /* 单声道源直接进入 inbuf */
    for (j = 0; j < frames; j++)
        obj->inbuf[SPATIAL_HIST + j] = in[j];

    /* 流式 FIR：单声道源分别与左右耳 HRIR 卷积 */
#if defined(__TI_COMPILER_VERSION__) && SPATIAL_BLOCK_FRAMES == 1024
#pragma MUST_ITERATE(1024, 1024, 1)
#endif
    for (j = 0; j < frames; j++) {
        long accL = 0;
        long accR = 0;
#if defined(__TI_COMPILER_VERSION__) && SPATIAL_HRIR_LEN == 512
#pragma MUST_ITERATE(512, 512, 8)
#pragma UNROLL(4)
#endif
        for (i = 0; i < SPATIAL_HRIR_LEN; i++) {
            int x = (int)xwin[j + i];
            accL += x * (int)hmixL[i];
            accR += x * (int)hmixR[i];
        }
        outL[j] = sat16(accL);
        outR[j] = sat16(accR);
    }

#if defined(__TI_COMPILER_VERSION__) && SPATIAL_BLOCK_FRAMES == 1024
#pragma MUST_ITERATE(1024, 1024, 1)
#pragma UNROLL(4)
#endif
    for (j = 0; j < frames; j++) {
        out[2 * j] = outL[j];
        out[2 * j + 1] = outR[j];
    }

    /* 保存本块末尾 HIST 个样本作为下一块的历史 */
    memcpy(obj->inbuf, &obj->inbuf[frames], SPATIAL_HIST * sizeof(short));
    obj->spatialBlockIndex++;

    /* report _how_ we accessed the 2 data buffers */
    XDM_CLEARACCESSMODE_WRITE(inBuf->accessMask);
    XDM_SETACCESSMODE_READ(inBuf->accessMask);

    XDM_CLEARACCESSMODE_READ(outBuf->accessMask);
    XDM_SETACCESSMODE_WRITE(outBuf->accessMask);

    /* Fill out the rest of the outArgs struct */
    outArgs->dataSize = 0;  /* TBD */
    outArgs->extendedError = 0;

    return (ISPHDEC1_EOK);
}


/*
 *  ======== SPHDEC1COPY_TI_control ========
 */
XDAS_Int32 SPHDEC1COPY_TI_control(ISPHDEC1_Handle handle, ISPHDEC1_Cmd id,
    ISPHDEC1_DynamicParams *dynParams, ISPHDEC1_Status *status)
{
    XDAS_Int32 retVal;
    SPHDEC1COPY_TI_Obj *obj = (SPHDEC1COPY_TI_Obj *)handle;

    /* validate arguments - this codec only supports "base" XDM. */
    if ((dynParams->size != sizeof(*dynParams)) ||
            (status->size != sizeof(*status))) {
        return (ISPHDEC1_EUNSUPPORTED);
    }

    /* initialize for the general case where we don't access the data buffer */
    XDM_CLEARACCESSMODE_READ(status->data.accessMask);
    XDM_CLEARACCESSMODE_WRITE(status->data.accessMask);

    switch (id) {
        case XDM_GETSTATUS:
        case XDM_GETBUFINFO:
            status->postFilter = obj->postFilter;
            status->extendedError = 0;
            status->compandingLaw = obj->compandingLaw;
            status->packingType = obj->packingType;
            status->codecSelection = obj->codecSelection;
            status->bitRate = obj->bitRate;

            status->bufInfo.minNumInBufs = MININBUFS;
            status->bufInfo.minNumOutBufs = MINOUTBUFS;
            status->bufInfo.minInBufSize[0] = MININBUFSIZE;
            status->bufInfo.minOutBufSize[0] = MINOUTBUFSIZE;

            retVal = ISPHDEC1_EOK;
            break;

        case XDM_SETPARAMS:
            obj->postFilter = dynParams->postFilter;
            retVal = ISPHDEC1_EOK;
            break;

        case XDM_SETDEFAULT:
            obj->compandingLaw = SPHDEC1COPY_TI_PARAMS.compandingLaw;
            obj->packingType = SPHDEC1COPY_TI_PARAMS.packingType;
            obj->codecSelection = SPHDEC1COPY_TI_PARAMS.codecSelection;
            obj->postFilter = ISPEECH1_POSTFILTER_DEFAULT;

            retVal = ISPHDEC1_EOK;
            break;

        case XDM_RESET:
        case XDM_FLUSH:
            retVal = ISPHDEC1_EOK;
            break;

        case XDM_GETVERSION:
            if ((status->data.buf != NULL) &&
                (status->data.bufSize >= strlen(VERSIONSTRING))) {
                strncpy((char *)status->data.buf, VERSIONSTRING,
                    strlen(VERSIONSTRING));

                /* null terminate the string */
                status->data.buf[strlen(VERSIONSTRING)] = '\0';

                /* strncpy wrote to the data buffer */
                XDM_SETACCESSMODE_WRITE(status->data.accessMask);

                retVal = ISPHDEC1_EOK;
            }
            else {
                retVal = ISPHDEC1_EFAIL;
            }

            break;

        default:
            /* unsupported cmd */
            retVal = ISPHDEC1_EFAIL;
            break;
    }

    return (retVal);
}
/*
 *  @(#) ti.xdais.dm.examples.sphdec1_copy; 2, 0, 0,1; 12-8-2011 11:55:16; /db/wtree/library/trees/dais/dais-v03/src/ xlibrary

 */

