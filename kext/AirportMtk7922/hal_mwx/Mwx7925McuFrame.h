/*
 * Mwx7925McuFrame.h — P10 Connac3 (MT7925) MCU send-frame assembly and
 * firmware-download op packaging helpers.
 *
 * Mirrors Linux:
 *   - mt7925_pci_mcu.c mt7925_mcu_send_message(): FW_SCATTER goes to the
 *     FWDL ring (MT_MCUQ_FWDL) as a raw payload without any MCU TXD; all
 *     other commands go to the WM ring (MT_MCUQ_WM);
 *   - mt7925_mcu.c mt7925_mcu_fill_message(): prepends a 48-byte UNI TXD
 *     (commands with __MCU_CMD_FIELD_UNI) or 64-byte non-UNI TXD; TXD0
 *     TX_BYTES = txdLen + payloadLen; FW_SCATTER is the exception that
 *     skips TXD creation.  Sequence numbers cycle 1..15, skipping 0;
 *   - mt76.h/mt76-dma.c raw MCU TX: the TXD+payload buffer is queued as a
 *     single DMA buffer on the MCU ring via a 16-byte ring descriptor
 *     (Mwx7925Ring.h); frames longer than the 14-bit descriptor length
 *     limit (0x3fff) are split across buffer pairs.
 *   - mt76-mcu.c __mt76_mcu_send_firmware(): FW_SCATTER chunks are at most
 *     4096 bytes on PCIe (2048 on SDIO).
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925McuFrame_h
#define Mwx7925McuFrame_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Dma.h"
#include "Mwx7925Mcu.h"
#include "Mwx7925Ring.h"
#include "Mwx7925FwPlan.h"

#define MWX7925_MCU_FWDL_SCATTER_MAX    4096u
/* ceil(0xffff / 0x3fff) = 5 DMA buffers for the largest MCU frame. */
#define MWX7925_MCU_FRAME_MAX_BUFS      5u

struct Mwx7925McuFrameInfo {
    uint32_t cmd;
    uint16_t txdLen;        /* 0 for raw FW_SCATTER, else 48 or 64 */
    uint16_t totalLen;      /* txdLen + payloadLen */
    uint8_t seq;
    uint8_t ring;           /* MWX7925_TXQ_MCU_WM or MWX7925_TXQ_FWDL */
    bool raw;               /* true for FW_SCATTER (no TXD) */
    uint8_t pad;
};

/* MCU TXD length: 0 for raw FW_SCATTER, 48 for UNI, 64 otherwise. */
static inline uint32_t
mwx7925McuFrameTxdLen(uint32_t cmd)
{
    if (mwx7925McuIsFwScatter(cmd))
        return 0u;
    if (cmd & MWX7925_MCU_CMD_UNI_BIT)
        return MWX7925_MCU_UNI_TXD_SIZE;
    return MWX7925_MCU_TXD_SIZE;
}

/* MCU TX ring index: FWDL for FW_SCATTER, WM otherwise. */
static inline uint8_t
mwx7925McuFrameRing(uint32_t cmd)
{
    return mwx7925McuIsFwScatter(cmd) ? MWX7925_TXQ_FWDL :
                                        MWX7925_TXQ_MCU_WM;
}

/*
 * Sequence counter matching mt7925_mcu_fill_message():
 *   seq = ++msg_seq & 0xf; if (!seq) seq = ++msg_seq & 0xf;
 * So the sequence is 1..15 with 0 skipped (returns 0 only for a null
 * counter).
 */
static inline uint8_t
mwx7925McuNextSeq(uint32_t *counter)
{
    if (!counter)
        return 0u;
    *counter = (*counter + 1u) & 0xfu;
    if (*counter == 0u)
        *counter = (*counter + 1u) & 0xfu;
    return (uint8_t)*counter;
}

/*
 * Assemble one complete MCU frame into dst: [TXD 48/64B][payload] for
 * normal/UNI commands, or raw [payload] for FW_SCATTER.  payloadLen==0 is
 * allowed for TXD-bearing commands (payload may be null); FW_SCATTER
 * requires 1..4096 bytes.  Returns false and leaves out untouched on
 * validation failure.
 */
static inline bool
mwx7925McuFrameBuild(uint8_t *dst, uint32_t cap, uint32_t cmd, uint8_t seq,
                     const uint8_t *payload, uint32_t payloadLen,
                     struct Mwx7925McuFrameInfo *out)
{
    uint32_t txdLen = mwx7925McuFrameTxdLen(cmd);
    uint32_t total;

    if (!dst)
        return false;
    if (txdLen == 0u) {
        if (!payload || payloadLen == 0u ||
            payloadLen > MWX7925_MCU_FWDL_SCATTER_MAX)
            return false;
        total = payloadLen;
    } else {
        if (payloadLen > 0xffffu - txdLen)
            return false;
        if (payloadLen > 0u && !payload)
            return false;
        total = txdLen + payloadLen;
    }
    if (cap < total)
        return false;

    if (txdLen == 0u) {
        mwx7925McuCopy(dst, payload, payloadLen);
    } else {
        if (txdLen == MWX7925_MCU_UNI_TXD_SIZE)
            mwx7925McuFillUniTxd(dst, cmd, (uint16_t)payloadLen, seq);
        else
            mwx7925McuFillTxd(dst, cmd, (uint16_t)payloadLen, seq);
        if (payloadLen > 0u)
            mwx7925McuCopy(dst + txdLen, payload, payloadLen);
    }

    if (out) {
        out->cmd = cmd;
        out->txdLen = (uint16_t)txdLen;
        out->totalLen = (uint16_t)total;
        out->seq = seq;
        out->ring = mwx7925McuFrameRing(cmd);
        out->raw = (txdLen == 0u);
        out->pad = 0;
    }
    return true;
}

/*
 * Split a contiguous DMA buffer into 14-bit-length ring buffers and build
 * its 16-byte ring descriptors (Mwx7925Ring.h).  frameLen is 1..0xffff;
 * dmaAddr .. dmaAddr+frameLen-1 must fit in 32 bits.  Fragments beyond
 * 0x3fff are paired (LAST_SEC0/LAST_SEC1 per Mwx7925RingDescBuild).
 * Returns false with *usedDescs = 0 on invalid input/capacity.
 */
static inline bool
mwx7925McuFrameDescs(uint64_t dmaAddr, uint32_t frameLen,
                     struct Mwx7925RingDesc *descs, uint32_t maxDescs,
                     uint32_t *usedDescs)
{
    struct Mwx7925RingBuf bufs[MWX7925_MCU_FRAME_MAX_BUFS];
    uint32_t nbufs = 0, off = 0;

    if (usedDescs)
        *usedDescs = 0;
    if (!descs || frameLen == 0u || frameLen > 0xffffu)
        return false;
    if (dmaAddr > 0xffffffffull ||
        dmaAddr + (uint64_t)frameLen - 1u > 0xffffffffull)
        return false;

    while (off < frameLen) {
        uint32_t chunk = frameLen - off;
        if (chunk > MWX7925_DMA_LEN_MAX)
            chunk = MWX7925_DMA_LEN_MAX;
        bufs[nbufs].addr = dmaAddr + off;
        bufs[nbufs].len = chunk;
        nbufs++;
        off += chunk;
    }
    return mwx7925RingDescBuild(descs, maxDescs, bufs, nbufs, usedDescs);
}

/*
 * Package one firmware-download plan op (Mwx7925FwPlan.h) as an MCU frame:
 *   - PLAN_SCATTER -> FW_SCATTER raw payload frame on FWDL ring;
 *   - other ops    -> non-UNI 64-byte TXD + payload from
 *                     mwx7925FwPlanFillPayload() on the WM ring.
 * Sequence is caller-managed (see mwx7925McuNextSeq()).
 */
static inline bool
mwx7925McuFrameBuildPlanOp(uint8_t *dst, uint32_t cap,
                           const struct Mwx7925FwPlanOp *op, uint8_t seq,
                           struct Mwx7925McuFrameInfo *out)
{
    uint32_t txdLen, payloadLen, total;

    if (!dst || !op)
        return false;
    payloadLen = op->payloadLen;
    txdLen = mwx7925McuFrameTxdLen(op->cmd);

    if (txdLen == 0u) {
        if (payloadLen == 0u || payloadLen > MWX7925_MCU_FWDL_SCATTER_MAX)
            return false;
        total = payloadLen;
    } else {
        if (payloadLen > 0xffffu - txdLen)
            return false;
        total = txdLen + payloadLen;
    }
    if (cap < total)
        return false;

    if (txdLen == 0u) {
        if (!mwx7925FwPlanFillPayload(op, dst, payloadLen))
            return false;
    } else {
        if (txdLen == MWX7925_MCU_UNI_TXD_SIZE)
            mwx7925McuFillUniTxd(dst, op->cmd, (uint16_t)payloadLen, seq);
        else
            mwx7925McuFillTxd(dst, op->cmd, (uint16_t)payloadLen, seq);
        if (payloadLen > 0u &&
            !mwx7925FwPlanFillPayload(op, dst + txdLen, payloadLen))
            return false;
    }

    if (out) {
        out->cmd = op->cmd;
        out->txdLen = (uint16_t)txdLen;
        out->totalLen = (uint16_t)total;
        out->seq = seq;
        out->ring = mwx7925McuFrameRing(op->cmd);
        out->raw = (txdLen == 0u);
        out->pad = 0;
    }
    return true;
}

#endif /* Mwx7925McuFrame_h */
