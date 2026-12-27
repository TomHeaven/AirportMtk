/*
 * Mwx7925FwLoad.h — P10 Connac3 (MT7925) firmware-download orchestrator
 * state machine (pure host, no I/O).
 *
 * Mirrors Linux mt792x_load_firmware() / mt76_connac2_load_patch() /
 * mt76_connac2_load_ram() / mt76_connac_mcu_send_ram_firmware():
 *   1. mt76_connac_mcu_restart(): send NIC_POWER_CTRL with payload
 *      { power_mode = 1, rsv[3] } (non-UNI TXD, WM ring, no wait_resp),
 *      then poll MT_TOP_MISC2_FW_PWR_ON (a timeout only warns and the
 *      download continues);
 *   2. PATCH_SEM_CONTROL op=1 (PATCH_SEM_GET, wait_resp): the response
 *      byte at offset 40 selects:
 *        PATCH_IS_DL (1)                -> skip all patch ops (including
 *                                          PATCH_FINISH and SEM_RELEASE,
 *                                          matching load_patch's early
 *                                          return) and go straight to RAM;
 *        PATCH_NOT_DL_SEM_SUCCESS (2)   -> run patch sections then
 *                                          PATCH_FINISH_REQ then
 *                                          PATCH_SEM_CONTROL op=0;
 *        anything else                  -> fail EAGAIN;
 *   3. patch/ram ops from Mwx7925FwPlan.h: INIT_DL / PATCH_FINISH /
 *      FW_START wait for a response (pending table + Mwx7925McuRx.h);
 *      FW_SCATTER chunks are sent wait_resp=false raw frames (no pending
 *      slot); PATCH_SEM_CONTROL op=0 response byte must be
 *      PATCH_REL_SEM_SUCCESS (3) else fail EAGAIN;
 *   4. after FW_START_REQ response succeeds, poll MT_TOP_MISC2_FW_N9_RDY;
 *      ready -> DONE, timeout -> fail EIO.
 *
 * The caller drives the machine: mwx7925FwLoadNext() produces the next
 * action/frame, and the caller feeds results back with
 * mwx7925FwLoadPowerOnResult(), mwx7925FwLoadOnResponse() /
 * mwx7925FwLoadOnTimeout(), and mwx7925FwLoadN9ReadyResult().  EAGAIN
 * responses (stale seq / wrong UNI cid) leave the request pending; any
 * other response result finishes it and failures cancel pending state.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925FwLoad_h
#define Mwx7925FwLoad_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925McuFrame.h"
#include "Mwx7925McuRx.h"

#define MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_FAIL    0u
#define MWX7925_FW_LOAD_PATCH_IS_DL              1u
#define MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS 2u
#define MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS    3u
#define MWX7925_FW_LOAD_RESTART_CMD \
    MWX7925_MCU_CMD(MWX7925_MCU_CMD_NIC_POWER_CTRL)
#define MWX7925_FW_LOAD_NO_OP                    0xffffffffu

enum Mwx7925FwLoadPhase {
    MWX7925_FW_LOAD_PHASE_START = 0,
    MWX7925_FW_LOAD_PHASE_POLL_PWR_ON = 1,
    MWX7925_FW_LOAD_PHASE_SEND_OP = 2,
    MWX7925_FW_LOAD_PHASE_WAIT_OP = 3,
    MWX7925_FW_LOAD_PHASE_POLL_N9 = 4,
    MWX7925_FW_LOAD_PHASE_DONE = 5,
    MWX7925_FW_LOAD_PHASE_FAILED = 6
};

enum Mwx7925FwLoadAction {
    MWX7925_FW_LOAD_ACT_NONE = 0,
    MWX7925_FW_LOAD_ACT_SEND_RESTART = 1,
    MWX7925_FW_LOAD_ACT_POLL_PWR_ON = 2,
    MWX7925_FW_LOAD_ACT_SEND_FRAME = 3,
    MWX7925_FW_LOAD_ACT_WAIT_RESPONSE = 4,
    MWX7925_FW_LOAD_ACT_POLL_N9_READY = 5,
    MWX7925_FW_LOAD_ACT_DONE = 6,
    MWX7925_FW_LOAD_ACT_FAILED = 7
};

struct Mwx7925FwLoadStep {
    uint8_t action;
    uint8_t waitResp;
    uint8_t seq;
    uint8_t pad;
    uint32_t opIndex;       /* plan op index, or MWX7925_FW_LOAD_NO_OP */
    uint32_t opKind;        /* Mwx7925FwPlanKind */
    int result;             /* MWX7925_MCU_RX_* */
    struct Mwx7925McuFrameInfo frame;
};

struct Mwx7925FwLoad {
    struct Mwx7925McuRxTable rx;
    const struct Mwx7925FwPlanOp *ops;
    uint32_t nOps;
    uint32_t semGetIdx;
    uint32_t patchFinishIdx;
    uint32_t semReleaseIdx;
    uint32_t ramStartIdx;
    uint32_t fwStartIdx;
    uint32_t opIdx;
    uint32_t pendingOpIndex;
    uint32_t pendingOpKind;
    uint32_t seqCounter;
    uint8_t phase;
    uint8_t pendingSeq;
    uint8_t lastPatchRet;
    uint8_t powerOnReady;
    bool patchSkipped;
    int result;
};

/*
 * Initialise from a prebuilt firmware-download plan.  Requires the plan
 * shape produced by Mwx7925FwPlanBuild(): ops[0] == SEM_GET, a PATCH_FINISH
 * followed by SEM_RELEASE, and the final op FW_START.
 */
static inline bool
mwx7925FwLoadInit(struct Mwx7925FwLoad *load,
                  const struct Mwx7925FwPlanOp *ops, uint32_t nOps)
{
    uint32_t i;
    uint32_t finishIdx = 0, releaseIdx = 0;
    bool foundFinish = false, foundRelease = false;

    if (!load)
        return false;
    mwx7925McuZero((uint8_t *)load, (uint32_t)sizeof(*load));
    mwx7925McuRxTableInit(&load->rx);
    if (!ops || nOps < 4u)
        return false;
    if (ops[0].kind != MWX7925_FW_PLAN_SEM_GET ||
        ops[nOps - 1u].kind != MWX7925_FW_PLAN_FW_START)
        return false;
    for (i = 0; i < nOps; i++) {
        if (ops[i].kind == MWX7925_FW_PLAN_PATCH_FINISH) {
            if (foundFinish)
                return false;
            finishIdx = i;
            foundFinish = true;
        } else if (ops[i].kind == MWX7925_FW_PLAN_SEM_RELEASE) {
            if (foundRelease)
                return false;
            releaseIdx = i;
            foundRelease = true;
        }
    }
    if (!foundFinish || !foundRelease || finishIdx >= releaseIdx ||
        releaseIdx + 1u > nOps - 1u)
        return false;

    load->ops = ops;
    load->nOps = nOps;
    load->semGetIdx = 0;
    load->patchFinishIdx = finishIdx;
    load->semReleaseIdx = releaseIdx;
    load->ramStartIdx = releaseIdx + 1u;
    load->fwStartIdx = nOps - 1u;
    load->phase = MWX7925_FW_LOAD_PHASE_START;
    load->result = MWX7925_MCU_RX_OK;
    return true;
}

/* Build the plan from patch/RAM images into caller-provided ops storage. */
static inline bool
mwx7925FwLoadInitFromImages(struct Mwx7925FwLoad *load,
                            const uint8_t *patch, uint32_t patchLen,
                            const uint8_t *ram, uint32_t ramLen,
                            struct Mwx7925FwPlanOp *ops, uint32_t capOps)
{
    int32_t n;
    if (!load || !ops)
        return false;
    n = mwx7925FwPlanBuild(patch, patchLen, ram, ramLen, ops, capOps);
    if (n <= 0 || (uint32_t)n > capOps)
        return false;
    return mwx7925FwLoadInit(load, ops, (uint32_t)n);
}

/*
 * Produce the next action.  For send actions the complete MCU frame is
 * written to frameBuf (must hold step->frame.totalLen bytes); returns
 * false (and leaves the state unchanged) on null args or insufficient
 * frame capacity.  The sequence counter advances for every emitted frame
 * (including raw FW_SCATTER and no-wait restart frames, matching
 * mt7925_mcu_fill_message).
 */
static inline bool
mwx7925FwLoadNext(struct Mwx7925FwLoad *load, uint8_t *frameBuf,
                  uint32_t frameCap, struct Mwx7925FwLoadStep *out)
{
    uint32_t tmpCtr;
    uint8_t seq;
    bool ok;

    if (!load || !out)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->opIndex = MWX7925_FW_LOAD_NO_OP;

    switch (load->phase) {
    case MWX7925_FW_LOAD_PHASE_START: {
        static const uint8_t restartPayload[4] = { 1u, 0u, 0u, 0u };
        tmpCtr = load->seqCounter;
        seq = mwx7925McuNextSeq(&tmpCtr);
        ok = mwx7925McuFrameBuild(frameBuf, frameCap,
                                  MWX7925_FW_LOAD_RESTART_CMD, seq,
                                  restartPayload, 4u, &out->frame);
        if (!ok)
            return false;
        load->seqCounter = tmpCtr;
        out->action = MWX7925_FW_LOAD_ACT_SEND_RESTART;
        out->waitResp = 0;
        out->seq = seq;
        out->result = MWX7925_MCU_RX_OK;
        load->phase = MWX7925_FW_LOAD_PHASE_POLL_PWR_ON;
        return true;
    }
    case MWX7925_FW_LOAD_PHASE_POLL_PWR_ON:
        out->action = MWX7925_FW_LOAD_ACT_POLL_PWR_ON;
        out->result = MWX7925_MCU_RX_OK;
        return true;
    case MWX7925_FW_LOAD_PHASE_SEND_OP: {
        const struct Mwx7925FwPlanOp *op;
        if (load->opIdx >= load->nOps) {
            load->phase = MWX7925_FW_LOAD_PHASE_FAILED;
            load->result = MWX7925_MCU_RX_EINVAL;
            out->action = MWX7925_FW_LOAD_ACT_FAILED;
            out->result = load->result;
            return true;
        }
        op = &load->ops[load->opIdx];
        tmpCtr = load->seqCounter;
        seq = mwx7925McuNextSeq(&tmpCtr);
        ok = mwx7925McuFrameBuildPlanOp(frameBuf, frameCap, op, seq,
                                        &out->frame);
        if (!ok)
            return false;
        if (op->kind == MWX7925_FW_PLAN_SCATTER) {
            load->seqCounter = tmpCtr;
            out->action = MWX7925_FW_LOAD_ACT_SEND_FRAME;
            out->waitResp = 0;
            out->seq = seq;
            out->opIndex = load->opIdx;
            out->opKind = op->kind;
            out->result = MWX7925_MCU_RX_OK;
            load->opIdx++;
            return true;
        }
        if (!mwx7925McuRxPendingAdd(&load->rx, op->cmd, seq, 0)) {
            load->phase = MWX7925_FW_LOAD_PHASE_FAILED;
            load->result = MWX7925_MCU_RX_EINVAL;
            out->action = MWX7925_FW_LOAD_ACT_FAILED;
            out->result = load->result;
            return true;
        }
        load->seqCounter = tmpCtr;
        load->pendingSeq = seq;
        load->pendingOpIndex = load->opIdx;
        load->pendingOpKind = op->kind;
        out->action = MWX7925_FW_LOAD_ACT_SEND_FRAME;
        out->waitResp = 1;
        out->seq = seq;
        out->opIndex = load->opIdx;
        out->opKind = op->kind;
        out->result = MWX7925_MCU_RX_OK;
        load->phase = MWX7925_FW_LOAD_PHASE_WAIT_OP;
        return true;
    }
    case MWX7925_FW_LOAD_PHASE_WAIT_OP:
        out->action = MWX7925_FW_LOAD_ACT_WAIT_RESPONSE;
        out->seq = load->pendingSeq;
        out->opIndex = load->pendingOpIndex;
        out->opKind = load->pendingOpKind;
        out->result = MWX7925_MCU_RX_OK;
        return true;
    case MWX7925_FW_LOAD_PHASE_POLL_N9:
        out->action = MWX7925_FW_LOAD_ACT_POLL_N9_READY;
        out->opIndex = load->fwStartIdx;
        out->result = MWX7925_MCU_RX_OK;
        return true;
    case MWX7925_FW_LOAD_PHASE_DONE:
        out->action = MWX7925_FW_LOAD_ACT_DONE;
        out->result = MWX7925_MCU_RX_OK;
        return true;
    case MWX7925_FW_LOAD_PHASE_FAILED:
    default:
        out->action = MWX7925_FW_LOAD_ACT_FAILED;
        out->result = load->result;
        return true;
    }
}

/* Report the MT_TOP_MISC2_FW_PWR_ON poll result; timeout only warns. */
static inline bool
mwx7925FwLoadPowerOnResult(struct Mwx7925FwLoad *load, bool ready)
{
    if (!load || load->phase != MWX7925_FW_LOAD_PHASE_POLL_PWR_ON)
        return false;
    load->powerOnReady = ready ? 1u : 0u;
    load->opIdx = 0u;
    load->phase = MWX7925_FW_LOAD_PHASE_SEND_OP;
    return true;
}

static inline void
mwx7925FwLoadFail(struct Mwx7925FwLoad *load, int result)
{
    load->phase = MWX7925_FW_LOAD_PHASE_FAILED;
    load->result = result;
}

/* Timeout waiting for the current pending response: cancel and fail. */
static inline bool
mwx7925FwLoadOnTimeout(struct Mwx7925FwLoad *load)
{
    if (!load || load->phase != MWX7925_FW_LOAD_PHASE_WAIT_OP)
        return false;
    (void)mwx7925McuRxTimeout(&load->rx, load->pendingSeq, 0);
    mwx7925FwLoadFail(load, MWX7925_MCU_RX_ETIMEDOUT);
    return true;
}

/*
 * Feed an MCU RX frame while waiting for a response.  A null/empty buffer
 * is treated as a timeout.  EAGAIN keeps waiting; any other error result
 * cancels pending state and fails.  On success the patch semaphore result
 * bytes select the next phase/op index.
 */
static inline bool
mwx7925FwLoadOnResponse(struct Mwx7925FwLoad *load, const uint8_t *buf,
                        uint32_t len, bool isMt7928)
{
    struct Mwx7925McuRxDispatchResult d;
    int res;

    if (!load || load->phase != MWX7925_FW_LOAD_PHASE_WAIT_OP)
        return false;
    if (!buf || len == 0u)
        return mwx7925FwLoadOnTimeout(load);

    res = mwx7925McuRxDispatch(&load->rx, buf, len, isMt7928, &d);
    if (res == MWX7925_MCU_RX_EAGAIN)
        return true;    /* keep waiting: stale seq / wrong cid */
    if (res != MWX7925_MCU_RX_OK) {
        /* Short/invalid frames do not consume a pending slot; clean up. */
        (void)mwx7925McuRxPendingCancel(&load->rx, load->pendingSeq);
        mwx7925FwLoadFail(load, res);
        return true;
    }

    if (load->pendingOpIndex == load->semGetIdx) {
        uint8_t sem = d.response.hasPatchRet ? d.response.patchRet : 0xffu;
        load->lastPatchRet = sem;
        if (sem == MWX7925_FW_LOAD_PATCH_IS_DL) {
            load->patchSkipped = true;
            load->opIdx = load->ramStartIdx;
            load->phase = MWX7925_FW_LOAD_PHASE_SEND_OP;
        } else if (sem == MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS) {
            load->opIdx = load->semGetIdx + 1u;
            load->phase = MWX7925_FW_LOAD_PHASE_SEND_OP;
        } else {
            mwx7925FwLoadFail(load, MWX7925_MCU_RX_EAGAIN);
        }
        return true;
    }

    if (load->pendingOpIndex == load->semReleaseIdx) {
        uint8_t rel = d.response.hasPatchRet ? d.response.patchRet : 0xffu;
        load->lastPatchRet = rel;
        if (rel != MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS) {
            mwx7925FwLoadFail(load, MWX7925_MCU_RX_EAGAIN);
        } else {
            load->opIdx = load->semReleaseIdx + 1u;
            load->phase = MWX7925_FW_LOAD_PHASE_SEND_OP;
        }
        return true;
    }

    if (load->pendingOpIndex == load->fwStartIdx) {
        load->phase = MWX7925_FW_LOAD_PHASE_POLL_N9;
        return true;
    }

    /* INIT_DL / PATCH_FINISH: advance to the next plan op. */
    load->opIdx = load->pendingOpIndex + 1u;
    load->phase = MWX7925_FW_LOAD_PHASE_SEND_OP;
    return true;
}

/* Report the MT_TOP_MISC2_FW_N9_RDY poll result: ready -> DONE, else EIO. */
static inline bool
mwx7925FwLoadN9ReadyResult(struct Mwx7925FwLoad *load, bool ready)
{
    if (!load || load->phase != MWX7925_FW_LOAD_PHASE_POLL_N9)
        return false;
    if (ready) {
        load->phase = MWX7925_FW_LOAD_PHASE_DONE;
        load->result = MWX7925_MCU_RX_OK;
    } else {
        mwx7925FwLoadFail(load, MWX7925_MCU_RX_EIO);
    }
    return true;
}

/* Cancel any pending response slot (cleanup helper). */
static inline uint32_t
mwx7925FwLoadCancelPending(struct Mwx7925FwLoad *load)
{
    if (!load)
        return 0u;
    return mwx7925McuRxPendingCancelAll(&load->rx);
}

#endif /* Mwx7925FwLoad_h */
