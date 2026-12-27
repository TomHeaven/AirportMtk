#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925FwLoad.h"

static uint16_t
rdLe16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
putLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void
makeRxd(uint8_t *rx, uint32_t len, uint8_t seq, uint8_t patchRet)
{
    memset(rx, 0, len);
    rx[36] = 0x01;      /* eid = UNI_EVENT_RESULT */
    rx[37] = seq;
    rx[38] = 0x00;
    rx[40] = patchRet;
}

static bool
readFile(const std::string &path, std::vector<uint8_t> &out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return false;
    }
    rewind(f);
    out.resize((size_t)sz);
    size_t got = fread(out.data(), 1, out.size(), f);
    fclose(f);
    return got == out.size();
}

static const uint8_t synthPatch[4] = { 0x11, 0x22, 0x33, 0x44 };
static const uint8_t synthRam[8] = { 0xa0, 0xa1, 0xa2, 0xa3,
                                     0xa4, 0xa5, 0xa6, 0xa7 };

static void
buildSynthOps(struct Mwx7925FwPlanOp *ops)
{
    const uint32_t semCmd =
        MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL);
    const uint32_t scatterCmd =
        MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER);

    memset(ops, 0, 8u * sizeof(*ops));
    ops[0].kind = MWX7925_FW_PLAN_SEM_GET;
    ops[0].cmd = semCmd;
    ops[0].payloadLen = 4;
    ops[0].option = 1;

    ops[1].kind = MWX7925_FW_PLAN_INIT_DL;
    ops[1].src = 0;
    ops[1].cmd = MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_START_REQ);
    ops[1].payloadLen = 12;
    ops[1].addr = 0x00900000u;
    ops[1].len = 10;
    ops[1].mode = 8;

    ops[2].kind = MWX7925_FW_PLAN_SCATTER;
    ops[2].src = 0;
    ops[2].cmd = scatterCmd;
    ops[2].payloadLen = 4;
    ops[2].len = 4;
    ops[2].scatterSrc = synthPatch;

    ops[3].kind = MWX7925_FW_PLAN_PATCH_FINISH;
    ops[3].cmd = MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_FINISH_REQ);
    ops[3].payloadLen = 4;

    ops[4].kind = MWX7925_FW_PLAN_SEM_RELEASE;
    ops[4].cmd = semCmd;
    ops[4].payloadLen = 4;
    ops[4].option = 0;

    ops[5].kind = MWX7925_FW_PLAN_INIT_DL;
    ops[5].src = 1;
    ops[5].cmd = MWX7925_MCU_CMD(MWX7925_MCU_CMD_TARGET_ADDRESS_LEN_REQ);
    ops[5].payloadLen = 12;
    ops[5].addr = 0x00001000u;
    ops[5].len = 8;
    ops[5].mode = 8;

    ops[6].kind = MWX7925_FW_PLAN_SCATTER;
    ops[6].src = 1;
    ops[6].cmd = scatterCmd;
    ops[6].payloadLen = 8;
    ops[6].len = 8;
    ops[6].scatterSrc = synthRam;

    ops[7].kind = MWX7925_FW_PLAN_FW_START;
    ops[7].src = 1;
    ops[7].cmd = MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_START_REQ);
    ops[7].payloadLen = 8;
    ops[7].addr = 0x00001000u;
    ops[7].option = 1;
}

/* Drive restart/pwr-on up to the first WAIT_RESPONSE; returns pending seq. */
static uint8_t
startAndGetSem(uint8_t *frame, uint8_t *rx, struct Mwx7925FwLoad &load,
               bool powerOnReady)
{
    struct Mwx7925FwLoadStep step;
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_RESTART);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_POLL_PWR_ON);
    assert(mwx7925FwLoadPowerOnResult(&load, powerOnReady));
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME);
    assert(step.waitResp == 1u && step.opIndex == 0u);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE);
    uint8_t seq = step.seq;
    (void)rx;
    return seq;
}

/* Advance from a waiting INIT_DL/PATCH_FINISH op through the response. */
static void
respondGeneric(struct Mwx7925FwLoad &load, uint8_t *rx, uint8_t seq,
               uint8_t patchRet)
{
    struct Mwx7925FwLoadStep step;
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE);
    assert(step.seq == seq);
    makeRxd(rx, 44, seq, patchRet);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
}

/* From a fresh load, run through patch completion to sem release wait. */
static uint8_t
runToSemReleaseWait(uint8_t *frame, uint8_t *rx, struct Mwx7925FwLoad &load)
{
    struct Mwx7925FwLoadStep step;
    uint8_t seq = startAndGetSem(frame, rx, load, true);
    makeRxd(rx, 44, seq, MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP && load.opIdx == 1u);

    /* Patch INIT_DL (ops[1]) -> response. */
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.opIndex == 1u);
    respondGeneric(load, rx, step.seq, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP && load.opIdx == 2u);

    /* Patch SCATTER (ops[2]) raw, no wait. */
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 0u && step.opIndex == 2u && step.frame.raw);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP && load.opIdx == 3u);

    /* PATCH_FINISH (ops[3]) -> response. */
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.opIndex == 3u);
    respondGeneric(load, rx, step.seq, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP && load.opIdx == 4u);

    /* SEM_RELEASE (ops[4]) sent and waiting. */
    assert(mwx7925FwLoadNext(&load, frame, 8192, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.opIndex == 4u &&
           step.opKind == MWX7925_FW_PLAN_SEM_RELEASE);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE);
    return step.seq;
}

int main()
{
    uint8_t frame[8192];
    uint8_t rx[64];
    struct Mwx7925FwLoadStep step;
    struct Mwx7925FwPlanOp ops[8];
    buildSynthOps(ops);

    /* Constants / init validation. */
    assert(MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_FAIL == 0u);
    assert(MWX7925_FW_LOAD_PATCH_IS_DL == 1u);
    assert(MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS == 2u);
    assert(MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS == 3u);
    assert(MWX7925_FW_LOAD_RESTART_CMD == 0x04u);
    assert(MWX7925_FW_LOAD_NO_OP == 0xffffffffu);

    struct Mwx7925FwLoad load;
    assert(!mwx7925FwLoadInit(0, ops, 8));
    assert(!mwx7925FwLoadInit(&load, 0, 8));
    assert(!mwx7925FwLoadInit(&load, ops, 0));
    assert(!mwx7925FwLoadInit(&load, ops, 3));

    struct Mwx7925FwPlanOp bad[8];
    memcpy(bad, ops, sizeof(bad));
    bad[0].kind = MWX7925_FW_PLAN_INIT_DL;
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[7].kind = MWX7925_FW_PLAN_SCATTER;
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[3].kind = MWX7925_FW_PLAN_INIT_DL;  /* no PATCH_FINISH */
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[4].kind = MWX7925_FW_PLAN_INIT_DL;  /* no SEM_RELEASE */
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[2].kind = MWX7925_FW_PLAN_PATCH_FINISH; /* duplicate finish */
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[5].kind = MWX7925_FW_PLAN_SEM_RELEASE; /* duplicate release */
    assert(!mwx7925FwLoadInit(&load, bad, 8));
    memcpy(bad, ops, sizeof(bad));
    bad[3].kind = MWX7925_FW_PLAN_SEM_RELEASE;  /* release before finish */
    bad[4].kind = MWX7925_FW_PLAN_PATCH_FINISH;
    assert(!mwx7925FwLoadInit(&load, bad, 8));

    /* Full synthetic flow (PATCH_NOT_DL_SEM_SUCCESS). */
    assert(mwx7925FwLoadInit(&load, ops, 8));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_START);
    assert(load.result == MWX7925_MCU_RX_OK);
    assert(load.semGetIdx == 0u && load.patchFinishIdx == 3u &&
           load.semReleaseIdx == 4u && load.ramStartIdx == 5u &&
           load.fwStartIdx == 7u);
    assert(!mwx7925FwLoadPowerOnResult(&load, true)); /* wrong phase */
    assert(!mwx7925FwLoadNext(0, frame, sizeof(frame), &step));
    assert(!mwx7925FwLoadNext(&load, frame, sizeof(frame), 0));

    /* Insufficient frame capacity leaves state untouched. */
    struct Mwx7925FwLoad lcap;
    assert(mwx7925FwLoadInit(&lcap, ops, 8));
    assert(!mwx7925FwLoadNext(&lcap, frame, 67, &step));
    assert(!mwx7925FwLoadNext(&lcap, 0, 0, &step));
    assert(lcap.phase == MWX7925_FW_LOAD_PHASE_START &&
           lcap.seqCounter == 0u);

    /* ACT_SEND_RESTART: NIC_POWER_CTRL {1,0,0,0}. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_RESTART);
    assert(step.waitResp == 0u && step.seq == 1u &&
           step.opIndex == MWX7925_FW_LOAD_NO_OP);
    assert(step.frame.cmd == 0x04u && step.frame.txdLen == 64u &&
           step.frame.totalLen == 68u &&
           step.frame.ring == MWX7925_TXQ_MCU_WM && !step.frame.raw);
    assert(rdLe32(frame + 0) == 0x41000044u);
    assert(rdLe32(frame + 4) == 0x00004000u);
    assert(rdLe16(frame + 32) == 36u);
    assert(frame[36] == 0x04u && frame[37] == 0xa0u &&
           frame[39] == 1u && frame[42] == 0u);
    assert(rdLe32(frame + 64) == 1u);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_POLL_PWR_ON);

    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_POLL_PWR_ON);
    assert(!mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(!mwx7925FwLoadOnTimeout(&load));
    assert(!mwx7925FwLoadN9ReadyResult(&load, true));
    assert(mwx7925FwLoadPowerOnResult(&load, true));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 0u);

    /* SEM_GET op0. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 2u &&
           step.opIndex == 0u && step.opKind == MWX7925_FW_PLAN_SEM_GET);
    assert(step.frame.cmd == 0x10u && step.frame.txdLen == 64u &&
           step.frame.totalLen == 68u);
    assert(rdLe32(frame + 0) == 0x41000044u);
    assert(rdLe16(frame + 32) == 36u);
    assert(rdLe32(frame + 64) == 1u);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_WAIT_OP);
    assert(mwx7925McuRxPendingCount(&load.rx) == 1u);
    assert(mwx7925FwLoadCancelPending(&lcap) == 0u);

    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE &&
           step.seq == 2u && step.opIndex == 0u &&
           step.opKind == MWX7925_FW_PLAN_SEM_GET);

    /* Wrong seq -> EAGAIN, pending slot kept. */
    makeRxd(rx, 44, 1, MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_WAIT_OP);
    assert(mwx7925McuRxPendingCount(&load.rx) == 1u);

    /* Valid SEM_GET response -> PATCH_NOT_DL_SEM_SUCCESS. */
    makeRxd(rx, 44, 2, MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 1u && load.lastPatchRet == 2u);
    assert(!load.patchSkipped);
    assert(mwx7925McuRxPendingCount(&load.rx) == 0u);

    /* Patch INIT_DL op1. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 3u && step.opIndex == 1u &&
           step.opKind == MWX7925_FW_PLAN_INIT_DL);
    assert(step.frame.cmd == 0x05u && step.frame.totalLen == 76u);
    assert(rdLe32(frame + 0) == 0x4100004cu);
    assert(rdLe32(frame + 64) == 0x00900000u &&
           rdLe32(frame + 68) == 10u && rdLe32(frame + 72) == 8u);
    respondGeneric(load, rx, 3u, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 2u);

    /* Patch SCATTER op2: raw frame, no wait/pending. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 0u && step.seq == 4u && step.opIndex == 2u &&
           step.opKind == MWX7925_FW_PLAN_SCATTER);
    assert(step.frame.raw && step.frame.txdLen == 0u &&
           step.frame.totalLen == 4u &&
           step.frame.ring == MWX7925_TXQ_FWDL);
    assert(memcmp(frame, synthPatch, 4) == 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 3u && mwx7925McuRxPendingCount(&load.rx) == 0u);

    /* PATCH_FINISH op3. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 5u && step.opIndex == 3u &&
           step.opKind == MWX7925_FW_PLAN_PATCH_FINISH);
    assert(step.frame.cmd == 0x07u && step.frame.totalLen == 68u);
    assert(rdLe32(frame + 64) == 0u);
    respondGeneric(load, rx, 5u, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 4u);

    /* SEM_RELEASE op4. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 6u && step.opIndex == 4u &&
           step.opKind == MWX7925_FW_PLAN_SEM_RELEASE);
    assert(step.frame.cmd == 0x10u && rdLe32(frame + 64) == 0u);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step) &&
           step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE &&
           step.seq == 6u);
    makeRxd(rx, 44, 6, MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 5u && load.lastPatchRet == 3u);
    assert(mwx7925McuRxPendingCount(&load.rx) == 0u);

    /* RAM INIT_DL op5 (target address cmd 0x01). */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 7u && step.opIndex == 5u &&
           step.opKind == MWX7925_FW_PLAN_INIT_DL);
    assert(step.frame.cmd == 0x01u && step.frame.totalLen == 76u);
    assert(rdLe32(frame + 64) == 0x00001000u &&
           rdLe32(frame + 68) == 8u && rdLe32(frame + 72) == 8u);
    respondGeneric(load, rx, 7u, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 6u);

    /* RAM SCATTER op6. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 0u && step.seq == 8u && step.opIndex == 6u &&
           step.frame.raw && step.frame.totalLen == 8u);
    assert(memcmp(frame, synthRam, 8) == 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.opIdx == 7u);

    /* FW_START op7. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.waitResp == 1u && step.seq == 9u && step.opIndex == 7u &&
           step.opKind == MWX7925_FW_PLAN_FW_START);
    assert(step.frame.cmd == 0x02u && step.frame.totalLen == 72u);
    assert(rdLe32(frame + 0) == 0x41000048u);
    assert(rdLe32(frame + 64) == 1u &&
           rdLe32(frame + 68) == 0x00001000u);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step) &&
           step.action == MWX7925_FW_LOAD_ACT_WAIT_RESPONSE &&
           step.seq == 9u);
    makeRxd(rx, 44, 9, 0);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_POLL_N9);
    assert(mwx7925McuRxPendingCount(&load.rx) == 0u);

    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_POLL_N9_READY &&
           step.opIndex == 7u);
    assert(mwx7925FwLoadN9ReadyResult(&load, true));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_DONE &&
           load.result == MWX7925_MCU_RX_OK);
    assert(!mwx7925FwLoadN9ReadyResult(&load, true));
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_DONE &&
           step.result == MWX7925_MCU_RX_OK);
    assert(mwx7925FwLoadNext(&load, 0, 0, &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_DONE);
    assert(mwx7925FwLoadCancelPending(&load) == 0u);

    /* PATCH_IS_DL: skip patch ops/finish/release, continue with RAM. */
    assert(mwx7925FwLoadInit(&load, ops, 8));
    uint8_t seq = startAndGetSem(frame, rx, load, false);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_WAIT_OP &&
           load.powerOnReady == 0u);  /* pwr-on timeout only warns */
    makeRxd(rx, 44, seq, MWX7925_FW_LOAD_PATCH_IS_DL);
    assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
    assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
           load.patchSkipped && load.opIdx == 5u &&
           load.lastPatchRet == 1u);
    assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
    /* Next must be RAM INIT_DL op5, not patch ops. */
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.opIndex == 5u && step.waitResp == 1u);
    respondGeneric(load, rx, step.seq, 0);
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.opIndex == 6u && step.waitResp == 0u);
    assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
    assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
           step.opIndex == 7u && step.waitResp == 1u &&
           step.opKind == MWX7925_FW_PLAN_FW_START);
    respondGeneric(load, rx, step.seq, 0);
    assert(load.phase == MWX7925_FW_LOAD_PHASE_POLL_N9);

    /* SEM_GET failure values -> EAGAIN. */
    {
        const uint8_t badSem[] = { 0u, 4u, 0xffu };
        for (uint32_t i = 0; i < sizeof(badSem); i++) {
            assert(mwx7925FwLoadInit(&load, ops, 8));
            uint8_t s = startAndGetSem(frame, rx, load, true);
            makeRxd(rx, 44, s, badSem[i]);
            assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
            assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
                   load.result == MWX7925_MCU_RX_EAGAIN);
            assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
            assert(mwx7925FwLoadNext(&load, 0, 0, &step));
            assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
                   step.result == MWX7925_MCU_RX_EAGAIN);
        }
    }

    /* SEM_RELEASE failure -> EAGAIN. */
    {
        assert(mwx7925FwLoadInit(&load, ops, 8));
        uint8_t relSeq = runToSemReleaseWait(frame, rx, load);
        makeRxd(rx, 44, relSeq, 2u);  /* not PATCH_REL_SEM_SUCCESS */
        assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_EAGAIN);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
               step.result == MWX7925_MCU_RX_EAGAIN);
    }

    /* Timeout paths: explicit timeout and null/empty response. */
    {
        assert(mwx7925FwLoadInit(&load, ops, 8));
        (void)startAndGetSem(frame, rx, load, true);
        assert(mwx7925McuRxPendingCount(&load.rx) == 1u);
        assert(mwx7925FwLoadOnTimeout(&load));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_ETIMEDOUT);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
               step.result == MWX7925_MCU_RX_ETIMEDOUT);

        assert(mwx7925FwLoadInit(&load, ops, 8));
        (void)startAndGetSem(frame, rx, load, true);
        assert(mwx7925FwLoadOnResponse(&load, 0, 0, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_ETIMEDOUT);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);

        /* CancelPending helper. */
        assert(mwx7925FwLoadInit(&load, ops, 8));
        (void)startAndGetSem(frame, rx, load, true);
        assert(mwx7925FwLoadCancelPending(&load) == 1u);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
        assert(mwx7925FwLoadCancelPending(&load) == 0u);
        assert(mwx7925FwLoadCancelPending(0) == 0u);
    }

    /* Malformed response: EINVAL, pending canceled. */
    {
        assert(mwx7925FwLoadInit(&load, ops, 8));
        (void)startAndGetSem(frame, rx, load, true);
        makeRxd(rx, 44, 2, 2);
        assert(mwx7925FwLoadOnResponse(&load, rx, 40, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_EINVAL);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
               step.result == MWX7925_MCU_RX_EINVAL);
    }

    /* UNI status error at INIT_DL: EAGAIN on cid mismatch, then ENOLINK. */
    {
        struct Mwx7925FwPlanOp opsUni[8];
        memcpy(opsUni, ops, sizeof(opsUni));
        opsUni[1].cmd = MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE;
        assert(mwx7925FwLoadInit(&load, opsUni, 8));
        uint8_t s = startAndGetSem(frame, rx, load, true);
        makeRxd(rx, 44, s, MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS);
        assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP &&
               load.opIdx == 1u);
        assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
               step.waitResp == 1u && step.opIndex == 1u);
        assert(step.frame.txdLen == 48u && step.frame.totalLen == 60u);
        assert(step.frame.cmd == MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE);
        assert(rdLe32(frame + 0) == 0x4100003cu);
        uint8_t useq = step.seq;

        /* Wrong UNI cid -> EAGAIN, kept waiting. */
        memset(rx, 0, sizeof(rx));
        rx[36] = 0x01; rx[37] = useq; rx[44] = 0x02;
        putLe32(rx + 48, 0);
        assert(mwx7925FwLoadOnResponse(&load, rx, 52, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_WAIT_OP &&
               mwx7925McuRxPendingCount(&load.rx) == 1u);

        /* Correct cid with wlan_failure status -> ENOLINK. */
        rx[44] = 0x01;
        putLe32(rx + 48, 0xc0000001u);
        assert(mwx7925FwLoadOnResponse(&load, rx, 52, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_ENOLINK);
        assert(mwx7925McuRxPendingCount(&load.rx) == 0u);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
               step.result == MWX7925_MCU_RX_ENOLINK);
    }

    /* Minimal 4-op plan: FW_START then N9-ready timeout -> EIO. */
    {
        struct Mwx7925FwPlanOp minOps[4];
        memset(minOps, 0, sizeof(minOps));
        minOps[0] = ops[0];
        minOps[1] = ops[3];
        minOps[2] = ops[4];
        minOps[3] = ops[7];
        assert(mwx7925FwLoadInit(&load, minOps, 4));
        assert(load.patchFinishIdx == 1u && load.semReleaseIdx == 2u &&
               load.ramStartIdx == 3u && load.fwStartIdx == 3u);
        uint8_t s = startAndGetSem(frame, rx, load, true);
        makeRxd(rx, 44, s, MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS);
        assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_SEND_OP);
        /* PATCH_FINISH ops[1] */
        assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
               step.opIndex == 1u && step.waitResp == 1u);
        respondGeneric(load, rx, step.seq, 0);
        /* SEM_RELEASE ops[2] */
        assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
               step.opIndex == 2u && step.waitResp == 1u);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        makeRxd(rx, 44, step.seq, MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS);
        assert(mwx7925FwLoadOnResponse(&load, rx, 44, false));
        /* FW_START ops[3] */
        assert(mwx7925FwLoadNext(&load, frame, sizeof(frame), &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_SEND_FRAME &&
               step.opIndex == 3u && step.waitResp == 1u);
        respondGeneric(load, rx, step.seq, 0);
        assert(load.phase == MWX7925_FW_LOAD_PHASE_POLL_N9);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_POLL_N9_READY &&
               step.opIndex == 3u);
        assert(mwx7925FwLoadN9ReadyResult(&load, false));
        assert(load.phase == MWX7925_FW_LOAD_PHASE_FAILED &&
               load.result == MWX7925_MCU_RX_EIO);
        assert(mwx7925FwLoadNext(&load, 0, 0, &step));
        assert(step.action == MWX7925_FW_LOAD_ACT_FAILED &&
               step.result == MWX7925_MCU_RX_EIO);
    }

    /* Real MT7925 firmware images: full flow and PATCH_IS_DL path. */
    {
        const char *rootEnv = getenv("MWX_REPO_ROOT");
        std::string root = rootEnv ? rootEnv : ".";
        std::vector<uint8_t> patch, ram;
        bool havePatch = readFile(root + "/fw/cache/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin", patch);
        bool haveRam = readFile(root + "/fw/cache/WIFI_RAM_CODE_MT7925_1_1.bin", ram);
        if (!havePatch || !haveRam) {
            printf("MWX_7925_FW_LOAD_REAL_SKIP (fw/cache MT7925 blobs absent)\n");
        } else {
            std::vector<struct Mwx7925FwPlanOp> realOps(400);
            struct Mwx7925FwLoad realLoad;
            assert(mwx7925FwLoadInitFromImages(&realLoad,
                                               patch.data(), (uint32_t)patch.size(),
                                               ram.data(), (uint32_t)ram.size(),
                                               realOps.data(), 400));
            assert(realLoad.nOps == 324u);
            assert(realLoad.semGetIdx == 0u &&
                   realLoad.patchFinishIdx == 50u &&
                   realLoad.semReleaseIdx == 51u &&
                   realLoad.ramStartIdx == 52u &&
                   realLoad.fwStartIdx == 323u);

            for (int mode = 0; mode < 2; mode++) {
                bool patchIsDl = (mode == 1);
                assert(mwx7925FwLoadInit(&realLoad, realOps.data(), 324));
                uint32_t frames = 0, restartFrames = 0, waitFrames = 0;
                uint32_t rawFrames = 0, waitResps = 0;
                bool done = false;

                assert(mwx7925FwLoadNext(&realLoad, frame, sizeof(frame), &step));
                assert(step.action == MWX7925_FW_LOAD_ACT_SEND_RESTART);
                restartFrames++;
                assert(mwx7925FwLoadNext(&realLoad, 0, 0, &step));
                assert(step.action == MWX7925_FW_LOAD_ACT_POLL_PWR_ON);
                assert(mwx7925FwLoadPowerOnResult(&realLoad, true));

                for (uint32_t guard = 0; guard < 1000u && !done; guard++) {
                    assert(mwx7925FwLoadNext(&realLoad, frame, sizeof(frame), &step));
                    switch (step.action) {
                    case MWX7925_FW_LOAD_ACT_SEND_FRAME:
                        frames++;
                        assert(step.opIndex < realLoad.nOps);
                        if (step.waitResp) {
                            waitFrames++;
                            assert(!step.frame.raw &&
                                   step.frame.txdLen == 64u);
                            assert(step.frame.cmd ==
                                   realOps[step.opIndex].cmd);
                        } else {
                            rawFrames++;
                            assert(step.frame.raw &&
                                   step.frame.txdLen == 0u);
                            assert(step.opIndex != realLoad.semReleaseIdx);
                            const struct Mwx7925FwPlanOp &op =
                                realOps[step.opIndex];
                            assert(op.kind == MWX7925_FW_PLAN_SCATTER);
                            assert(step.frame.totalLen == op.payloadLen &&
                                   op.payloadLen <= 4096u);
                            assert(memcmp(frame, op.scatterSrc,
                                          op.payloadLen) == 0);
                        }
                        break;
                    case MWX7925_FW_LOAD_ACT_WAIT_RESPONSE: {
                        uint8_t pr = 0;
                        if (step.opIndex == realLoad.semGetIdx)
                            pr = patchIsDl ?
                                 MWX7925_FW_LOAD_PATCH_IS_DL :
                                 MWX7925_FW_LOAD_PATCH_NOT_DL_SEM_SUCCESS;
                        else if (step.opIndex == realLoad.semReleaseIdx)
                            pr = MWX7925_FW_LOAD_PATCH_REL_SEM_SUCCESS;
                        makeRxd(rx, 44, step.seq, pr);
                        assert(mwx7925FwLoadOnResponse(&realLoad, rx, 44,
                                                       false));
                        waitResps++;
                        break;
                    }
                    case MWX7925_FW_LOAD_ACT_POLL_N9_READY:
                        assert(mwx7925FwLoadN9ReadyResult(&realLoad, true));
                        assert(realLoad.phase == MWX7925_FW_LOAD_PHASE_DONE);
                        done = true;
                        break;
                    case MWX7925_FW_LOAD_ACT_DONE:
                        done = true;
                        break;
                    default:
                        assert(false);
                    }
                }
                assert(done);
                assert(realLoad.phase == MWX7925_FW_LOAD_PHASE_DONE &&
                       realLoad.result == MWX7925_MCU_RX_OK);
                assert(mwx7925McuRxPendingCount(&realLoad.rx) == 0u);
                assert(restartFrames == 1u);
                if (!patchIsDl) {
                    assert(frames == 324u);
                    assert(waitFrames == 10u && waitResps == 10u);
                    assert(rawFrames == 314u);
                    assert(!realLoad.patchSkipped);
                } else {
                    assert(realLoad.patchSkipped);
                    assert(frames == 273u);
                    assert(waitFrames == 6u && waitResps == 6u);
                    assert(rawFrames == 267u);
                }
                printf("MWX_7925_FW_LOAD_REAL_OK mode=%s frames=%u wait=%u raw=%u\n",
                       patchIsDl ? "is_dl" : "full", frames + restartFrames,
                       waitFrames, rawFrames);
            }
        }
    }

    (void)rdLe16;
    printf("MWX_7925_FW_LOAD_TEST_OK\n");
    return 0;
}
