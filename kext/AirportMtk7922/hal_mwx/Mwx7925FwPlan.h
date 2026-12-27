/*
 * Mwx7925FwPlan.h — P10 Connac3 (MT7925) firmware download command planner.
 *
 * Pure, host-testable planner that turns a validated MT7925 patch image and
 * RAM image (see Mwx7925Fw.h) into the ordered MCU command plan used by
 * Linux mt792x_load_firmware() / mt76_connac2_load_patch() /
 * mt76_connac2_load_ram() / mt76_connac_mcu_send_ram_firmware():
 *
 *   PATCH_SEM_GET
 *   for each patch section:
 *     init-download (PATCH_START_REQ or TARGET_ADDRESS_LEN_REQ)
 *     FW_SCATTER chunks (<= 4096 bytes)
 *   PATCH_FINISH_REQ
 *   PATCH_SEM_RELEASE
 *   for each RAM region (skipping FW_FEATURE_NON_DL):
 *     init-download (addr/len/dl_mode)
 *     FW_SCATTER chunks (<= 4096 bytes)
 *   FW_START_REQ (override addr + option)
 *
 * Followed by polling MT_CONN_ON_MISC MT_TOP_MISC2_FW_N9_RDY (not a command).
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925FwPlan_h
#define Mwx7925FwPlan_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Fw.h"

#define MWX7925_FW_SCATTER_MAX          4096u

enum Mwx7925FwPlanKind {
    MWX7925_FW_PLAN_SEM_GET = 0,
    MWX7925_FW_PLAN_INIT_DL = 1,
    MWX7925_FW_PLAN_SCATTER = 2,
    MWX7925_FW_PLAN_PATCH_FINISH = 3,
    MWX7925_FW_PLAN_SEM_RELEASE = 4,
    MWX7925_FW_PLAN_FW_START = 5
};

struct Mwx7925FwPlanOp {
    uint8_t kind;
    uint8_t src;            /* 0: patch image, 1: RAM image */
    uint8_t pad[2];
    uint32_t cmd;           /* non-UNI MCU command ID (e.g. 0x10/0x05/0xee/0x02) */
    uint32_t payloadLen;    /* request payload length (or scatter chunk bytes) */
    uint32_t addr;          /* INIT_DL target addr / FW_START override addr */
    uint32_t len;           /* INIT_DL length / scatter chunk length */
    uint32_t mode;          /* INIT_DL download mode */
    uint32_t option;        /* SEM_GET/SEM_RELEASE op, or FW_START option */
    uint32_t srcOffset;     /* scatter offset inside patch/ram image */
    const uint8_t *scatterSrc; /* scatter payload pointer (null otherwise) */
};

/*
 * Build the ordered plan.  If ops is non-null, up to cap entries are written;
 * the total required entry count is always returned (or -1 if either image
 * fails validation).  Call with (0, 0) to query the count.
 */
static inline int32_t
mwx7925FwPlanBuild(const uint8_t *patch, uint32_t patchLen,
                   const uint8_t *ram, uint32_t ramLen,
                   struct Mwx7925FwPlanOp *ops, uint32_t cap)
{
    uint32_t nPatch = 0, total = 0, i;
    uint8_t nRam = 0;
    uint32_t override = 0, option = 0;

    if (patch == 0 || ram == 0 ||
        !mwx7925FwValidatePatch(patch, patchLen, &nPatch) ||
        !mwx7925FwValidateRam(ram, ramLen, &nRam, 0))
        return -1;

#define MWX7925_PLAN_EMIT(k, c, pl, a, l, m, opt, so, sp, st) do { \
        if (ops != 0 && total < cap) { \
            struct Mwx7925FwPlanOp o; \
            mwx7925McuZero((uint8_t *)&o, (uint32_t)sizeof(o)); \
            o.kind = (uint8_t)(k); \
            o.src = (uint8_t)(st); \
            o.cmd = (c); \
            o.payloadLen = (pl); \
            o.addr = (a); \
            o.len = (l); \
            o.mode = (m); \
            o.option = (opt); \
            o.srcOffset = (so); \
            o.scatterSrc = (sp); \
            ops[total] = o; \
        } \
        total++; \
    } while (0)

    /* 1. Take the patch semaphore (op = PATCH_SEM_GET = 1). */
    MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_SEM_GET,
                      MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL),
                      4, 0, 0, 0, 1, 0, 0, 0);

    /* 2. Patch sections: init-download + FW_SCATTER chunks. */
    for (i = 0; i < nPatch; i++) {
        struct Mwx7925PatchSecInfo si;
        uint32_t chunks, j;
        if (!mwx7925FwPatchSecParse(patch, patchLen, i, &si))
            return -1;
        MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_INIT_DL,
                          mwx7925FwInitDownloadCmd(si.addr),
                          12, si.addr, si.len,
                          mwx7925FwPatchDataMode(si.secKeyIdx),
                          0, 0, 0, 0);
        chunks = si.len ? (si.len - 1u) / MWX7925_FW_SCATTER_MAX + 1u : 0u;
        for (j = 0; j < chunks; j++) {
            uint32_t remain = si.len - j * MWX7925_FW_SCATTER_MAX;
            uint32_t clen = remain > MWX7925_FW_SCATTER_MAX ?
                            MWX7925_FW_SCATTER_MAX : remain;
            uint32_t soff = si.offs + j * MWX7925_FW_SCATTER_MAX;
            MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_SCATTER,
                              MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER),
                              clen, 0, clen, 0, 0, soff, patch + soff, 0);
        }
    }

    /* 3. Finish patch and release the patch semaphore (op = 0). */
    MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_PATCH_FINISH,
                      MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_FINISH_REQ),
                      4, 0, 0, 0, 0, 0, 0, 0);
    MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_SEM_RELEASE,
                      MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL),
                      4, 0, 0, 0, 0, 0, 0, 0);

    /* 4. RAM regions: init-download + FW_SCATTER chunks (NON_DL skipped). */
    for (i = 0; i < nRam; i++) {
        struct Mwx7925FwRegionInfo ri;
        uint32_t chunks, j;
        if (!mwx7925FwRamRegion(ram, ramLen, i, &ri))
            return -1;
        if (ri.featureSet & MWX7925_FW_FEATURE_NON_DL)
            continue;
        MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_INIT_DL,
                          mwx7925FwInitDownloadCmd(ri.addr),
                          12, ri.addr, ri.len,
                          mwx7925FwRamDlMode(ri.featureSet, false),
                          0, 0, 0, 1);
        chunks = ri.len ? (ri.len - 1u) / MWX7925_FW_SCATTER_MAX + 1u : 0u;
        for (j = 0; j < chunks; j++) {
            uint32_t remain = ri.len - j * MWX7925_FW_SCATTER_MAX;
            uint32_t clen = remain > MWX7925_FW_SCATTER_MAX ?
                            MWX7925_FW_SCATTER_MAX : remain;
            uint32_t soff = ri.dataOffset + j * MWX7925_FW_SCATTER_MAX;
            MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_SCATTER,
                              MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER),
                              clen, 0, clen, 0, 0, soff, ram + soff, 1);
        }
    }

    /* 5. Start WM firmware with override address/option. */
    if (!mwx7925FwRamStartParams(ram, ramLen, &override, &option))
        return -1;
    MWX7925_PLAN_EMIT(MWX7925_FW_PLAN_FW_START,
                      MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_START_REQ),
                      8, override, 0, 0, option, 0, 0, 0);

#undef MWX7925_PLAN_EMIT
    return (int32_t)total;
}

/* Fill the MCU request payload for one plan op (scatter copies source). */
static inline bool
mwx7925FwPlanFillPayload(const struct Mwx7925FwPlanOp *op, uint8_t *dst,
                         uint32_t cap)
{
    if (op == 0 || dst == 0)
        return false;
    switch (op->kind) {
    case MWX7925_FW_PLAN_SEM_GET:
        if (cap < 4u)
            return false;
        mwx7925PutLe32(dst, 1u);
        return true;
    case MWX7925_FW_PLAN_SEM_RELEASE:
        if (cap < 4u)
            return false;
        mwx7925PutLe32(dst, 0u);
        return true;
    case MWX7925_FW_PLAN_PATCH_FINISH:
        if (cap < 4u)
            return false;
        mwx7925FwFillPatchFinishReq(dst);
        return true;
    case MWX7925_FW_PLAN_INIT_DL:
        if (cap < 12u)
            return false;
        mwx7925FwFillInitDownloadReq(dst, op->addr, op->len, op->mode);
        return true;
    case MWX7925_FW_PLAN_SCATTER:
        if (cap < op->payloadLen)
            return false;
        if (op->payloadLen != 0) {
            if (op->scatterSrc == 0)
                return false;
            mwx7925McuCopy(dst, op->scatterSrc, op->payloadLen);
        }
        return true;
    case MWX7925_FW_PLAN_FW_START:
        if (cap < 8u)
            return false;
        mwx7925FwFillStartReq(dst, op->addr, op->option);
        return true;
    default:
        return false;
    }
}

#endif /* Mwx7925FwPlan_h */
