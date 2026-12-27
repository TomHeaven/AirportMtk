#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925McuFrame.h"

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

int main()
{
    const uint32_t cmdUniScan = MWX7925_MCU_UNI_CMD_SCAN_REQ;
    const uint32_t cmdUniQuery =
        MWX7925_MCU_UNI_QUERY(MWX7925_MCU_UNI_ID_SCAN_REQ);
    const uint32_t cmdNonUni =
        MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL);
    const uint32_t cmdScatter =
        MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER);

    assert(MWX7925_MCU_FWDL_SCATTER_MAX == 4096u);
    assert(MWX7925_MCU_FRAME_MAX_BUFS == 5u);
    assert(MWX7925_TXQ_MCU_WM == 15u);
    assert(MWX7925_TXQ_FWDL == 16u);

    /* Header length and ring classification. */
    assert(mwx7925McuFrameTxdLen(cmdUniScan) == 48u);
    assert(mwx7925McuFrameTxdLen(cmdUniQuery) == 48u);
    assert(mwx7925McuFrameTxdLen(cmdNonUni) == 64u);
    assert(mwx7925McuFrameTxdLen(cmdScatter) == 0u);
    assert(mwx7925McuFrameRing(cmdUniScan) == MWX7925_TXQ_MCU_WM);
    assert(mwx7925McuFrameRing(cmdNonUni) == MWX7925_TXQ_MCU_WM);
    assert(mwx7925McuFrameRing(cmdScatter) == MWX7925_TXQ_FWDL);

    /* Sequence helper: 1..15, skipping 0. */
    {
        uint32_t ctr = 0;
        uint8_t seq = 0;
        for (int i = 1; i <= 15; i++) {
            seq = mwx7925McuNextSeq(&ctr);
            assert(seq == (uint8_t)i);
        }
        assert(mwx7925McuNextSeq(&ctr) == 1u);
        assert(mwx7925McuNextSeq(&ctr) == 2u);
        for (int i = 0; i < 40; i++)
            assert(mwx7925McuNextSeq(&ctr) != 0u);

        ctr = 14;
        assert(mwx7925McuNextSeq(&ctr) == 15u);
        assert(mwx7925McuNextSeq(&ctr) == 1u);
        ctr = 0xffffffffu;
        assert(mwx7925McuNextSeq(&ctr) == 1u);
        assert(mwx7925McuNextSeq(0) == 0u);
    }

    /* UNI frame: 48B TXD + payload. */
    {
        uint8_t payload[20];
        for (uint32_t i = 0; i < sizeof(payload); i++)
            payload[i] = (uint8_t)(0x30u + i);
        uint8_t frame[128];
        memset(frame, 0xaa, sizeof(frame));
        struct Mwx7925McuFrameInfo info;
        memset(&info, 0xee, sizeof(info));
        assert(mwx7925McuFrameBuild(frame, sizeof(frame), cmdUniScan, 5,
                                    payload, sizeof(payload), &info));
        assert(info.cmd == cmdUniScan);
        assert(info.txdLen == 48u && info.totalLen == 68u);
        assert(info.seq == 5u && info.ring == MWX7925_TXQ_MCU_WM);
        assert(!info.raw && info.pad == 0u);

        uint8_t expTxd[48];
        mwx7925McuFillUniTxd(expTxd, cmdUniScan, (uint16_t)sizeof(payload), 5);
        assert(memcmp(frame, expTxd, 48) == 0);
        assert(memcmp(frame + 48, payload, sizeof(payload)) == 0);
        assert(rdLe32(frame + 0) == 0x41000044u);   /* 68 bytes, CMD, Q0 */
        assert(rdLe32(frame + 4) == 0x00004000u);   /* HDR_FORMAT_CMD */
        assert(rdLe16(frame + 32) == 20u + 16u);    /* UNI len field */
        assert(rdLe16(frame + 34) == 0x0016u);
        assert(frame[37] == 0xa0u);
        assert(frame[39] == 5u);
        assert(frame[42] == 0u);                    /* S2D_H2N */
        assert(frame[43] == MWX7925_MCU_UNI_EXT_ACK);

        /* Query option (0x3) and empty payload. */
        memset(frame, 0xaa, sizeof(frame));
        assert(mwx7925McuFrameBuild(frame, sizeof(frame), cmdUniQuery, 6,
                                    0, 0, &info));
        assert(info.txdLen == 48u && info.totalLen == 48u);
        assert(info.seq == 6u && !info.raw);
        assert(rdLe32(frame + 0) == 0x41000030u);   /* 48 bytes */
        assert(rdLe16(frame + 32) == 16u);
        assert(frame[43] == MWX7925_MCU_UNI_QUERY_ACK);

        /* Optional out pointer + capacity boundary + rejections. */
        assert(mwx7925McuFrameBuild(frame, 68, cmdUniScan, 5,
                                    payload, sizeof(payload), 0));
        memset(frame, 0xaa, sizeof(frame));
        assert(!mwx7925McuFrameBuild(frame, 67, cmdUniScan, 5,
                                     payload, sizeof(payload), &info));
        for (uint32_t i = 0; i < 68; i++)
            assert(frame[i] == 0xaa);
        assert(!mwx7925McuFrameBuild(0, 128, cmdUniScan, 5,
                                     payload, sizeof(payload), &info));
        assert(!mwx7925McuFrameBuild(frame, 128, cmdUniScan, 5,
                                     0, sizeof(payload), &info));
        assert(!mwx7925McuFrameBuild(frame, 128, cmdUniScan, 5,
                                     payload, 0xffffu - 48u + 1u, &info));

        /* Maximum UNI payload: total 0xffff, TX_BYTES=0xffff. */
        uint32_t maxPayload = 0xffffu - 48u;
        std::vector<uint8_t> big(maxPayload);
        for (uint32_t i = 0; i < maxPayload; i++)
            big[i] = (uint8_t)(i * 7u);
        std::vector<uint8_t> out(maxPayload + 48u);
        assert(mwx7925McuFrameBuild(out.data(), (uint32_t)out.size(),
                                    cmdUniScan, 9, big.data(), maxPayload,
                                    &info));
        assert(info.totalLen == 0xffffu && info.txdLen == 48u);
        assert(rdLe32(out.data()) == 0x4100ffffu);
        assert(rdLe16(out.data() + 32) == (uint16_t)(maxPayload + 16u));
        assert(memcmp(out.data() + 48, big.data(), maxPayload) == 0);
    }

    /* Non-UNI frame: 64B TXD + payload. */
    {
        uint8_t payload[4] = { 1, 0, 0, 0 };
        uint8_t frame[128];
        memset(frame, 0xaa, sizeof(frame));
        struct Mwx7925McuFrameInfo info;
        assert(mwx7925McuFrameBuild(frame, sizeof(frame), cmdNonUni, 7,
                                    payload, sizeof(payload), &info));
        assert(info.cmd == cmdNonUni);
        assert(info.txdLen == 64u && info.totalLen == 68u);
        assert(info.seq == 7u && info.ring == MWX7925_TXQ_MCU_WM);
        assert(!info.raw);

        uint8_t expTxd[64];
        mwx7925McuFillTxd(expTxd, cmdNonUni, (uint16_t)sizeof(payload), 7);
        assert(memcmp(frame, expTxd, 64) == 0);
        assert(memcmp(frame + 64, payload, sizeof(payload)) == 0);
        assert(rdLe32(frame + 0) == 0x41000044u);
        assert(rdLe32(frame + 4) == 0x00004000u);
        assert(rdLe16(frame + 32) == 4u + 32u);
        assert(rdLe16(frame + 34) == 0x8000u);      /* MCU_PQ_ID(1,0x20) */
        assert(frame[36] == 0x10u);
        assert(frame[37] == 0xa0u);
        assert(frame[38] == 3u);                    /* MCU_Q_NA */
        assert(frame[39] == 7u);
        assert(frame[42] == 0u);

        /* Empty payload allowed for TXD-bearing command. */
        assert(mwx7925McuFrameBuild(frame, sizeof(frame), cmdNonUni, 8,
                                    0, 0, &info));
        assert(info.txdLen == 64u && info.totalLen == 64u);
        assert(rdLe32(frame + 0) == 0x41000040u);
        assert(rdLe16(frame + 32) == 32u);

        memset(frame, 0xaa, sizeof(frame));
        assert(!mwx7925McuFrameBuild(frame, 67, cmdNonUni, 7,
                                     payload, 4, &info));
        for (uint32_t i = 0; i < 64; i++)
            assert(frame[i] == 0xaa);
        assert(!mwx7925McuFrameBuild(frame, sizeof(frame), cmdNonUni, 7,
                                     0, 4, &info));

        /* Maximum non-UNI payload: total 0xffff. */
        uint32_t maxPayload = 0xffffu - 64u;
        std::vector<uint8_t> big(maxPayload, 0x5du);
        std::vector<uint8_t> out(maxPayload + 64u);
        assert(mwx7925McuFrameBuild(out.data(), (uint32_t)out.size(),
                                    cmdNonUni, 11, big.data(), maxPayload,
                                    &info));
        assert(info.totalLen == 0xffffu && info.txdLen == 64u);
        assert(rdLe32(out.data()) == 0x4100ffffu);
        assert(rdLe16(out.data() + 32) == (uint16_t)(maxPayload + 32u));
    }

    /* FW_SCATTER: raw payload, no TXD, FWDL ring, max 4096 bytes. */
    {
        uint8_t payload[500];
        for (uint32_t i = 0; i < sizeof(payload); i++)
            payload[i] = (uint8_t)(0xa5u ^ (uint8_t)i);
        uint8_t frame[4096];
        memset(frame, 0xee, sizeof(frame));
        struct Mwx7925McuFrameInfo info;
        assert(mwx7925McuFrameBuild(frame, sizeof(frame), cmdScatter, 13,
                                    payload, sizeof(payload), &info));
        assert(info.cmd == cmdScatter);
        assert(info.txdLen == 0u && info.totalLen == 500u);
        assert(info.seq == 13u && info.ring == MWX7925_TXQ_FWDL);
        assert(info.raw);
        assert(memcmp(frame, payload, sizeof(payload)) == 0);
        assert(frame[500] == 0xee);                 /* nothing past payload */

        /* Sequence does not change the raw bytes. */
        uint8_t frame2[4096];
        assert(mwx7925McuFrameBuild(frame2, sizeof(frame2), cmdScatter, 1,
                                    payload, sizeof(payload), &info));
        assert(info.seq == 1u);
        assert(memcmp(frame, frame2, sizeof(payload)) == 0);

        /* 4096 boundary. */
        std::vector<uint8_t> big(4096, 0x3c);
        std::vector<uint8_t> out(4096);
        assert(mwx7925McuFrameBuild(out.data(), (uint32_t)out.size(),
                                    cmdScatter, 2, big.data(), 4096, &info));
        assert(info.totalLen == 4096u && info.raw);
        assert(memcmp(out.data(), big.data(), 4096) == 0);
        memset(frame, 0xee, sizeof(frame));
        assert(!mwx7925McuFrameBuild(frame, 4095, cmdScatter, 2,
                                     big.data(), 4096, &info));
        for (uint32_t i = 0; i < 4096; i++)
            assert(frame[i] == 0xee);
        assert(!mwx7925McuFrameBuild(frame, 4096, cmdScatter, 2,
                                     big.data(), 4097, &info));
        assert(!mwx7925McuFrameBuild(frame, 4096, cmdScatter, 2,
                                     0, 4096, &info));
        assert(!mwx7925McuFrameBuild(frame, 4096, cmdScatter, 2,
                                     big.data(), 0, &info));
        assert(!mwx7925McuFrameBuild(0, 4096, cmdScatter, 2,
                                     big.data(), 4096, &info));
    }

    /* Contiguous frame -> ring descriptors with 0x3fff splitting. */
    {
        struct Mwx7925RingDesc descs[3];
        uint32_t used = 0;

        /* 64-byte frame -> one descriptor. */
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925McuFrameDescs(0x00100000ull, 64u, descs, 3, &used));
        assert(used == 1u);
        assert(descs[0].buf0 == 0x00100000u && descs[0].buf1 == 0u &&
               descs[0].info == 0u);
        assert(descs[0].ctrl == 0x40400000u);
        assert(descs[1].buf0 == 0xaaaaaaaau);

        /* 0x3fff boundary -> one descriptor with LAST_SEC0. */
        assert(mwx7925McuFrameDescs(0x00200000ull, 0x3fffu, descs, 3, &used));
        assert(used == 1u);
        assert(descs[0].buf0 == 0x00200000u);
        assert(descs[0].ctrl == 0x7fff0000u);
        assert(mwx7925DmaCtlLen0(descs[0].ctrl) == 0x3fffu &&
               mwx7925DmaCtlLast0(descs[0].ctrl));

        /* 0x3fff + 1 -> one pair descriptor, len0/len1 + LAST_SEC1. */
        assert(mwx7925McuFrameDescs(0x00300000ull, 0x4000u, descs, 3, &used));
        assert(used == 1u);
        assert(descs[0].buf0 == 0x00300000u && descs[0].buf1 == 0x00303fffu);
        assert(descs[0].ctrl == 0x3fff4001u);
        assert(mwx7925DmaCtlLen0(descs[0].ctrl) == 0x3fffu &&
               mwx7925DmaCtlLen1(descs[0].ctrl) == 1u);
        assert(mwx7925DmaCtlLast1(descs[0].ctrl) &&
               !mwx7925DmaCtlLast0(descs[0].ctrl));

        /* 0xffff -> five 0x3fff chunks -> three descriptors. */
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925McuFrameDescs(0x00400000ull, 0xffffu, descs, 3, &used));
        assert(used == 3u);
        assert(descs[0].buf0 == 0x00400000u && descs[0].buf1 == 0x00403fffu);
        assert(descs[0].ctrl == 0x3fff3fffu);
        assert(descs[1].buf0 == 0x00407ffeu && descs[1].buf1 == 0x0040bffdu);
        assert(descs[1].ctrl == 0x3fff3fffu);
        assert(descs[2].buf0 == 0x0040fffcu && descs[2].buf1 == 0u);
        assert(descs[2].ctrl == 0x40030000u);
        assert(mwx7925DmaCtlLen0(descs[2].ctrl) == 3u &&
               mwx7925DmaCtlLast0(descs[2].ctrl));

        /* Capacity / bounds validation, atomic on error. */
        memset(descs, 0xaa, sizeof(descs));
        used = 99;
        assert(!mwx7925McuFrameDescs(0x00400000ull, 0xffffu, descs, 2, &used));
        assert(used == 0u && descs[0].buf0 == 0xaaaaaaaau);
        assert(mwx7925McuFrameDescs(0x00100000ull, 64u, descs, 3, 0));
        assert(!mwx7925McuFrameDescs(0x1000ull, 64u, 0, 3, &used));
        assert(!mwx7925McuFrameDescs(0x1000ull, 0u, descs, 3, &used));
        assert(!mwx7925McuFrameDescs(0x1000ull, 0x10000u, descs, 3, &used));
        assert(!mwx7925McuFrameDescs(0x100000000ull, 64u, descs, 3, &used));
        assert(!mwx7925McuFrameDescs(0xffffffffull, 2u, descs, 3, &used));
        assert(mwx7925McuFrameDescs(0xffffffffull, 1u, descs, 3, &used));
        assert(used == 1u && descs[0].buf0 == 0xffffffffu &&
               mwx7925DmaCtlLen0(descs[0].ctrl) == 1u);
    }

    /* Real MT7925 firmware download plan: encode every op as an MCU frame. */
    {
        const char *rootEnv = getenv("MWX_REPO_ROOT");
        std::string root = rootEnv ? rootEnv : ".";
        std::vector<uint8_t> patch, ram;
        bool havePatch = readFile(root + "/fw/cache/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin", patch);
        bool haveRam = readFile(root + "/fw/cache/WIFI_RAM_CODE_MT7925_1_1.bin", ram);
        if (!havePatch || !haveRam) {
            printf("MWX_7925_MCU_FRAME_REAL_SKIP (fw/cache MT7925 blobs absent)\n");
        } else {
            int32_t count = mwx7925FwPlanBuild(patch.data(),
                                               (uint32_t)patch.size(),
                                               ram.data(),
                                               (uint32_t)ram.size(), 0, 0);
            assert(count == 324);
            std::vector<struct Mwx7925FwPlanOp> ops((size_t)count);
            assert(mwx7925FwPlanBuild(patch.data(), (uint32_t)patch.size(),
                                      ram.data(), (uint32_t)ram.size(),
                                      ops.data(), (uint32_t)ops.size()) ==
                   count);

            uint32_t seqCtr = 0;
            uint32_t wmCount = 0, fwdlCount = 0, scatterCount = 0;
            for (size_t i = 0; i < ops.size(); i++) {
                const struct Mwx7925FwPlanOp &op = ops[i];
                uint8_t seq = mwx7925McuNextSeq(&seqCtr);
                assert(seq >= 1u && seq <= 15u);
                uint32_t txdLen = mwx7925McuFrameTxdLen(op.cmd);
                uint32_t total = txdLen + op.payloadLen;
                assert(total <= 4096u + 64u);

                uint8_t frame[4200];
                struct Mwx7925McuFrameInfo info;
                memset(frame, 0xaa, sizeof(frame));
                assert(!mwx7925McuFrameBuildPlanOp(frame, total - 1u, &op,
                                                   seq, &info));
                assert(frame[0] == 0xaa);
                assert(mwx7925McuFrameBuildPlanOp(frame, sizeof(frame), &op,
                                                  seq, &info));
                assert(info.cmd == op.cmd && info.seq == seq);
                assert(info.txdLen == txdLen && info.totalLen == total);
                assert(info.raw == (txdLen == 0u));
                assert(info.ring == (txdLen == 0u ? MWX7925_TXQ_FWDL :
                                                     MWX7925_TXQ_MCU_WM));

                if (op.kind == MWX7925_FW_PLAN_SCATTER) {
                    assert(op.cmd == cmdScatter);
                    assert(txdLen == 0u && op.src <= 1u);
                    assert(op.payloadLen == op.len &&
                           op.payloadLen >= 1u && op.payloadLen <= 4096u);
                    assert(info.ring == MWX7925_TXQ_FWDL && info.raw);
                    assert(memcmp(frame, op.scatterSrc, op.payloadLen) == 0);
                    scatterCount++;
                    fwdlCount++;
                } else {
                    assert(txdLen == 64u);
                    uint8_t expTxd[64];
                    mwx7925McuFillTxd(expTxd, op.cmd,
                                      (uint16_t)op.payloadLen, seq);
                    assert(memcmp(frame, expTxd, 64) == 0);
                    uint8_t expPayload[32];
                    assert(op.payloadLen <= sizeof(expPayload));
                    memset(expPayload, 0, sizeof(expPayload));
                    assert(mwx7925FwPlanFillPayload(&op, expPayload,
                                                    op.payloadLen));
                    assert(memcmp(frame + 64, expPayload,
                                  op.payloadLen) == 0);
                    assert(rdLe32(frame) ==
                           mwx7925Txd0((uint16_t)total,
                                       MWX7925_TX_TYPE_CMD,
                                       MWX7925_TX_MCU_PORT_RX_Q0));
                    assert(rdLe16(frame + 32) ==
                           (uint16_t)(op.payloadLen + 32u));
                    assert(frame[36] == (uint8_t)(op.cmd & 0xffu));
                    assert(frame[37] == 0xa0u);
                    assert(frame[39] == seq);
                    assert(frame[42] == 0u);
                    assert(info.ring == MWX7925_TXQ_MCU_WM && !info.raw);
                    wmCount++;
                }

                uint64_t dmaBase = 0x10000000ull + (uint64_t)i * 0x10000ull;
                struct Mwx7925RingDesc descs[3];
                uint32_t used = 0;
                assert(mwx7925McuFrameDescs(dmaBase, total, descs, 3,
                                            &used));
                assert(used == 1u); /* all plan frames are <= 4096 bytes */
                assert(descs[0].buf0 == (uint32_t)dmaBase);
                assert(mwx7925DmaCtlLen0(descs[0].ctrl) == total);
                assert(mwx7925DmaCtlLast0(descs[0].ctrl) &&
                       !mwx7925DmaCtlLast1(descs[0].ctrl));
                assert(descs[0].buf1 == 0u && descs[0].info == 0u);
            }
            assert(scatterCount == 314u);
            assert(fwdlCount == 314u);
            assert(wmCount == 10u);
            assert(wmCount + fwdlCount == (uint32_t)ops.size());

            /* First op SEM_GET payload = 1; last op FW_START override/option. */
            assert(ops.front().kind == MWX7925_FW_PLAN_SEM_GET);
            assert(ops.back().kind == MWX7925_FW_PLAN_FW_START);
            uint8_t frame[128];
            struct Mwx7925McuFrameInfo info;
            assert(mwx7925McuFrameBuildPlanOp(frame, sizeof(frame),
                                              &ops.front(), 1, &info));
            assert(rdLe32(frame + 64) == 1u);
            assert(mwx7925McuFrameBuildPlanOp(frame, sizeof(frame),
                                              &ops.back(), 2, &info));
            assert(rdLe32(frame + 64) == ops.back().option);
            assert(rdLe32(frame + 68) == ops.back().addr);
            assert(ops.back().addr == 0x0090d000u);
            assert(ops.back().option == MWX7925_FW_START_OVERRIDE);

            printf("MWX_7925_MCU_FRAME_REAL_OK ops=%d wm=%u fwdl=%u\n",
                   count, wmCount, fwdlCount);
        }
    }

    printf("MWX_7925_MCU_FRAME_TEST_OK\n");
    return 0;
}
