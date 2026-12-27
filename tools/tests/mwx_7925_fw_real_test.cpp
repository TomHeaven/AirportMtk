#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925FwPlan.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Fw.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Pwr.h"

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

static uint32_t
rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
checkPayload(const struct Mwx7925FwPlanOp &op,
             const uint8_t *patch, uint32_t patchLen,
             const uint8_t *ram, uint32_t ramLen)
{
    uint8_t buf[MWX7925_FW_SCATTER_MAX];
    uint32_t cap = op.payloadLen;

    assert(cap >= 4u && cap <= sizeof(buf));
    assert(!mwx7925FwPlanFillPayload(&op, buf, cap - 1u));
    memset(buf, 0xaa, sizeof(buf));
    assert(mwx7925FwPlanFillPayload(&op, buf, cap));
    assert(cap == sizeof(buf) || buf[cap] == 0xaa);

    switch (op.kind) {
    case MWX7925_FW_PLAN_SEM_GET:
        assert(cap == 4u && rdLe32(buf) == 1u);
        break;
    case MWX7925_FW_PLAN_SEM_RELEASE:
        assert(cap == 4u && rdLe32(buf) == 0u);
        break;
    case MWX7925_FW_PLAN_PATCH_FINISH:
        assert(cap == 4u && rdLe32(buf) == 0u);
        break;
    case MWX7925_FW_PLAN_INIT_DL:
        assert(cap == 12u);
        assert(rdLe32(buf + 0) == op.addr);
        assert(rdLe32(buf + 4) == op.len);
        assert(rdLe32(buf + 8) == op.mode);
        break;
    case MWX7925_FW_PLAN_FW_START:
        assert(cap == 8u);
        assert(rdLe32(buf + 0) == op.option);
        assert(rdLe32(buf + 4) == op.addr);
        break;
    case MWX7925_FW_PLAN_SCATTER: {
        assert(op.src <= 1u);
        assert(op.payloadLen == op.len && op.len >= 1u &&
               op.len <= MWX7925_FW_SCATTER_MAX);
        const uint8_t *base = op.src ? ram : patch;
        uint32_t baseLen = op.src ? ramLen : patchLen;
        assert(op.scatterSrc == base + op.srcOffset);
        assert(op.srcOffset <= baseLen && op.len <= baseLen - op.srcOffset);
        assert(memcmp(buf, op.scatterSrc, op.len) == 0);
        break;
    }
    default:
        assert(0);
    }
}

int main()
{
    const char *rootEnv = getenv("MWX_REPO_ROOT");
    std::string root = rootEnv ? rootEnv : ".";
    std::vector<uint8_t> patch, ram;

    bool havePatch = readFile(root + "/fw/cache/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin", patch);
    bool haveRam = readFile(root + "/fw/cache/WIFI_RAM_CODE_MT7925_1_1.bin", ram);
    if (!havePatch || !haveRam) {
        printf("MWX_7925_FW_REAL_TEST_SKIP (fw/cache MT7925 blobs absent)\n");
        return 0;
    }

    const uint32_t patchLen = (uint32_t)patch.size();
    const uint32_t ramLen = (uint32_t)ram.size();
    assert(patchLen == 188192u);
    assert(ramLen == 1391224u);

    /* Patch header and sections. */
    struct Mwx7925PatchHdrInfo ph;
    assert(mwx7925FwParsePatchHdr(patch.data(), patchLen, &ph));
    assert(strcmp(ph.platform, "ALPS") == 0);
    uint32_t nPatch = 0;
    assert(mwx7925FwValidatePatch(patch.data(), patchLen, &nPatch));
    assert(nPatch == 2u);

    static const uint32_t expPatchAddr[2] = { 0x00900000u, 0xe0002800u };
    static const uint32_t expPatchOffs[2] = { 224u, 39776u };
    static const uint32_t expPatchLen[2] = { 39552u, 148416u };
    struct Mwx7925PatchSecInfo secs[2];
    for (uint32_t i = 0; i < 2; i++) {
        assert(mwx7925FwPatchSecParse(patch.data(), patchLen, i, &secs[i]));
        assert(secs[i].type == 0x00030002u);
        assert((secs[i].type & MWX7925_PATCH_SEC_TYPE_MASK) ==
               MWX7925_PATCH_SEC_TYPE_INFO);
        assert(secs[i].offs == expPatchOffs[i]);
        assert(secs[i].size == expPatchLen[i]);
        assert(secs[i].addr == expPatchAddr[i]);
        assert(secs[i].len == expPatchLen[i]);
        assert(secs[i].secKeyIdx == 0x01000000u);
        assert(secs[i].offs + secs[i].len <= patchLen);
    }
    struct Mwx7925PatchSecInfo secOob;
    assert(!mwx7925FwPatchSecParse(patch.data(), patchLen, 2, &secOob));

    /* RAM trailer and regions. */
    struct Mwx7925FwTrailerInfo ti;
    assert(mwx7925FwParseTrailer(ram.data(), ramLen, &ti));
    assert(ti.chipId == 0x18u);
    assert(ti.formatVer == 2u);
    assert(ti.formatFlag == 1u);
    assert(ti.nRegion == 5u);
    assert(strcmp(ti.fwVer, "____000000") == 0);
    assert(strcmp(ti.buildDate, "20261126113102") == 0);
    assert(ti.crc == 0x4cd359b6u);

    uint8_t nRam = 0;
    uint32_t dataBytes = 0;
    assert(mwx7925FwValidateRam(ram.data(), ramLen, &nRam, &dataBytes));
    assert(nRam == 5u);
    assert(dataBytes == 1390816u);
    assert(ramLen - MWX7925_FW_TRAILER_SIZE - 5u * MWX7925_FW_REGION_SIZE ==
           1390988u);

    static const uint32_t expRegAddr[5] = {
        0x0090d000u, 0x02212800u, 0x00404000u, 0xe0026c00u, 0x00000000u
    };
    static const uint32_t expRegLen[5] = {
        77200u, 382928u, 32720u, 594896u, 303072u
    };
    static const uint8_t expRegFeat[5] = { 0x21, 0x01, 0x01, 0x01, 0x40 };
    static const uint8_t expRegType[5] = { 0, 0, 0, 0, 2 };
    uint32_t cum = 0, nonDlLen = 0;
    struct Mwx7925FwRegionInfo regs[5];
    for (uint32_t i = 0; i < 5; i++) {
        assert(mwx7925FwRamRegion(ram.data(), ramLen, i, &regs[i]));
        assert(regs[i].decompCrc == 0u);
        assert(regs[i].decompLen == 0u);
        assert(regs[i].decompBlkSz == 0u);
        assert(regs[i].addr == expRegAddr[i]);
        assert(regs[i].len == expRegLen[i]);
        assert(regs[i].featureSet == expRegFeat[i]);
        assert(regs[i].type == expRegType[i]);
        assert(regs[i].dataOffset == cum);
        cum += regs[i].len;
        if (regs[i].featureSet & MWX7925_FW_FEATURE_NON_DL)
            nonDlLen += regs[i].len;
    }
    assert(cum == dataBytes);
    assert(nonDlLen == 303072u);
    struct Mwx7925FwRegionInfo regOob;
    assert(!mwx7925FwRamRegion(ram.data(), ramLen, 5, &regOob));

    uint32_t override = 0, option = 0;
    assert(mwx7925FwRamStartParams(ram.data(), ramLen, &override, &option));
    assert(override == 0x0090d000u);
    assert(option == MWX7925_FW_START_OVERRIDE);

    /* Expected command plan count. */
    uint32_t expectedOps = 1u;                  /* SEM_GET */
    uint32_t patchScatterChunks = 0;
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t chunks = (secs[i].len + MWX7925_FW_SCATTER_MAX - 1u) /
                          MWX7925_FW_SCATTER_MAX;
        patchScatterChunks += chunks;
        expectedOps += 1u + chunks;
    }
    expectedOps += 2u;                          /* PATCH_FINISH + SEM_RELEASE */
    uint32_t ramScatterChunks = 0;
    for (uint32_t i = 0; i < 5; i++) {
        if (regs[i].featureSet & MWX7925_FW_FEATURE_NON_DL)
            continue;
        uint32_t chunks = (regs[i].len + MWX7925_FW_SCATTER_MAX - 1u) /
                          MWX7925_FW_SCATTER_MAX;
        ramScatterChunks += chunks;
        expectedOps += 1u + chunks;
    }
    expectedOps += 1u;                          /* FW_START */
    assert(patchScatterChunks == 47u);
    assert(ramScatterChunks == 267u);
    assert(expectedOps == 324u);

    int32_t count = mwx7925FwPlanBuild(patch.data(), patchLen,
                                       ram.data(), ramLen, 0, 0);
    assert(count == (int32_t)expectedOps);
    assert(mwx7925FwPlanBuild(patch.data(), patchLen - 1u,
                              ram.data(), ramLen, 0, 0) == -1);
    {
        /* Corrupt region 0 length -> RAM validation/build must fail. */
        uint32_t regLenOff = ramLen - MWX7925_FW_TRAILER_SIZE -
                             5u * MWX7925_FW_REGION_SIZE + 20u;
        uint8_t saved[4];
        memcpy(saved, ram.data() + regLenOff, 4);
        memset(ram.data() + regLenOff, 0xff, 4);
        assert(!mwx7925FwValidateRam(ram.data(), ramLen, 0, 0));
        assert(mwx7925FwPlanBuild(patch.data(), patchLen,
                                  ram.data(), ramLen, 0, 0) == -1);
        memcpy(ram.data() + regLenOff, saved, 4);
        assert(mwx7925FwValidateRam(ram.data(), ramLen, 0, 0));
    }

    /* Truncated op buffer still reports the full count and fills a prefix. */
    struct Mwx7925FwPlanOp smallOps[3];
    memset(smallOps, 0xee, sizeof(smallOps));
    assert(mwx7925FwPlanBuild(patch.data(), patchLen, ram.data(), ramLen,
                              smallOps, 3) == (int32_t)expectedOps);
    assert(smallOps[0].kind == MWX7925_FW_PLAN_SEM_GET);
    assert(smallOps[1].kind == MWX7925_FW_PLAN_INIT_DL);
    assert(smallOps[2].kind == MWX7925_FW_PLAN_SCATTER);
    checkPayload(smallOps[0], patch.data(), patchLen, ram.data(), ramLen);

    std::vector<struct Mwx7925FwPlanOp> ops(expectedOps);
    assert(mwx7925FwPlanBuild(patch.data(), patchLen, ram.data(), ramLen,
                              ops.data(), (uint32_t)ops.size()) ==
           (int32_t)expectedOps);

    size_t idx = 0;
    assert(ops[idx].kind == MWX7925_FW_PLAN_SEM_GET);
    assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL));
    assert(ops[idx].payloadLen == 4u && ops[idx].option == 1u);
    checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
    idx++;

    uint32_t patchBytesPlanned = 0;
    for (uint32_t i = 0; i < 2; i++) {
        assert(ops[idx].kind == MWX7925_FW_PLAN_INIT_DL);
        assert(ops[idx].src == 0u);
        assert(ops[idx].cmd == mwx7925FwInitDownloadCmd(secs[i].addr));
        assert(ops[idx].addr == secs[i].addr);
        assert(ops[idx].len == secs[i].len);
        assert(ops[idx].mode == mwx7925FwPatchDataMode(secs[i].secKeyIdx));
        assert(ops[idx].payloadLen == 12u);
        checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
        idx++;

        uint32_t sum = 0;
        while (idx < ops.size() && ops[idx].kind == MWX7925_FW_PLAN_SCATTER &&
               ops[idx].src == 0u) {
            uint32_t remain = secs[i].len - sum;
            uint32_t expChunk = remain > MWX7925_FW_SCATTER_MAX ?
                                MWX7925_FW_SCATTER_MAX : remain;
            assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER));
            assert(ops[idx].srcOffset == secs[i].offs + sum);
            assert(ops[idx].len == expChunk && ops[idx].payloadLen == expChunk);
            checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
            sum += expChunk;
            idx++;
        }
        assert(sum == secs[i].len);
        patchBytesPlanned += sum;
    }
    assert(patchBytesPlanned == 187968u);

    assert(ops[idx].kind == MWX7925_FW_PLAN_PATCH_FINISH);
    assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_FINISH_REQ));
    assert(ops[idx].payloadLen == 4u);
    checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
    idx++;
    assert(ops[idx].kind == MWX7925_FW_PLAN_SEM_RELEASE);
    assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL));
    assert(ops[idx].payloadLen == 4u && ops[idx].option == 0u);
    checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
    idx++;

    uint32_t ramBytesPlanned = 0;
    for (uint32_t i = 0; i < 5; i++) {
        if (regs[i].featureSet & MWX7925_FW_FEATURE_NON_DL)
            continue;
        assert(ops[idx].kind == MWX7925_FW_PLAN_INIT_DL);
        assert(ops[idx].src == 1u);
        assert(ops[idx].cmd == mwx7925FwInitDownloadCmd(regs[i].addr));
        assert(ops[idx].addr == regs[i].addr);
        assert(ops[idx].len == regs[i].len);
        assert(ops[idx].mode == mwx7925FwRamDlMode(regs[i].featureSet, false));
        assert(ops[idx].payloadLen == 12u);
        checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
        idx++;

        uint32_t sum = 0;
        while (idx < ops.size() && ops[idx].kind == MWX7925_FW_PLAN_SCATTER &&
               ops[idx].src == 1u) {
            uint32_t remain = regs[i].len - sum;
            uint32_t expChunk = remain > MWX7925_FW_SCATTER_MAX ?
                                MWX7925_FW_SCATTER_MAX : remain;
            assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER));
            assert(ops[idx].srcOffset == regs[i].dataOffset + sum);
            assert(ops[idx].len == expChunk && ops[idx].payloadLen == expChunk);
            checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
            sum += expChunk;
            idx++;
        }
        assert(sum == regs[i].len);
        ramBytesPlanned += sum;
    }
    assert(ramBytesPlanned == dataBytes - nonDlLen);

    assert(idx == ops.size() - 1u);
    assert(ops[idx].kind == MWX7925_FW_PLAN_FW_START);
    assert(ops[idx].cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_START_REQ));
    assert(ops[idx].payloadLen == 8u);
    assert(ops[idx].addr == override && ops[idx].option == option);
    checkPayload(ops[idx], patch.data(), patchLen, ram.data(), ramLen);
    idx++;
    assert(idx == ops.size());

        /* P10-4j: real RAM firmware CLC region (region 4: NON_DL, type 2). */
    {
        const uint8_t *clc = 0;
        uint32_t clcLen = 0;
        assert(mwx7925FwFindClcRegion(ram.data(), ramLen, &clc, &clcLen));
        assert(clcLen == 303072u);
        assert(clc == ram.data() + 1087744u);
        const uint8_t *t0 = 0, *t1 = 0;
        uint32_t t0Len = 0, t1Len = 0;
        assert(mwx7925PwrClcFindTable(clc, clcLen, 0, 0, &t0, &t0Len));
        assert(t0Len == 48536u && t0[4] == 0 && t0[5] == 2 && t0[8] == 62);
        assert(mwx7925PwrClcFindTable(clc, clcLen, 1, 0, &t1, &t1Len));
        assert(t1Len == 46446u && t1[4] == 1 && t1[8] == 59);
        assert(mwx7925PwrClcFindTable(clc, clcLen, 0, 1, &t0, &t0Len));
        assert(t0Len == 48934u && t0[8] == 63);
        assert(!mwx7925PwrClcFindTable(clc, clcLen, 2, 0, &t0, &t0Len) ||
               t0Len == 112u);   /* idx 2 BE_CTRL record is present but skipped by driver */
        const uint8_t *tbl = 0;
        uint32_t tblLen = 0;
        assert(mwx7925PwrClcFindTable(clc, clcLen, 0, 0, &tbl, &tblLen));
        uint8_t rule[8];
        const uint8_t us[2] = { 'U', 'S' };
        const uint8_t zz[2] = { '0', '0' };
        assert(mwx7925PwrClcFindRule(tbl, tblLen, us, rule));
        assert(rule[0] == 'U' && rule[1] == 'S' && rule[4] >= 1);
        uint32_t so = 0, sl = 0;
        assert(mwx7925PwrClcSegmentBounds(tbl, tblLen, rule[4], &so, &sl));
        assert(sl > 0 && sl <= 2048 && so + sl <= tblLen - 16);
        uint8_t req[MWX7925_PWR_CLC_REQ_HDR_BYTES + MWX7925_PWR_CLC_MAX_SEGMENT];
        int32_t rl = mwx7925PwrBuildClcReq(req, sizeof(req), tbl, tblLen,
                                           rule, 1, 0);
        assert(rl == (int32_t)(84u + sl));
        assert(mwx7925GetLe16(req + 4) == 3);
        assert(mwx7925GetLe16(req + 6) == (uint16_t)(rl - 4));
        assert(req[8] == 2 && mwx7925GetLe16(req + 10) == (uint16_t)sl);
        assert(req[12] == 0 && req[13] == 1 && req[16] == 'U' && req[17] == 'S');
        assert(memcmp(req + 84, tbl + 16 + so, sl) == 0);
        assert(mwx7925PwrClcFindRule(tbl, tblLen, zz, rule));
        /* P10-4n: representative countries across both encap values and both
         * tables: rule lookup, segment bounds, CLC request build; unknown
         * alpha-2 "QQ" is absent and falls back to world "00". */
        {
            static const char *const countries[6] = {
                "US", "CA", "CN", "DE", "JP", "GB"
            };
            static const bool expFcc[6] = {
                true, true, false, false, false, false
            };
            static const uint32_t expCh[6] = { 36, 36, 38, 38, 38, 38 };
            for (size_t ci = 0; ci < 6; ci++) {
                uint8_t cc[2];
                assert(mwx7925PwrNormalizeCountry(countries[ci], cc));
                assert(cc[0] == (uint8_t)countries[ci][0]);
                assert(cc[1] == (uint8_t)countries[ci][1]);
                assert(mwx7925PwrFccCountry(cc) == expFcc[ci]);
                uint8_t d2[13], df2[13], d5[25], df5[25];
                uint8_t dn2 = 0, dn5 = 0;
                uint32_t dn = mwx7925PwrDomainChannels(cc, d2, df2, d5, df5,
                                                       &dn2, &dn5);
                assert(dn == expCh[ci]);
                assert(dn2 == (expFcc[ci] ? 11u : 13u) && dn5 == 25u);
                assert((df5[20] == 0) == expFcc[ci]);   /* ch149 */
                assert(df5[4] == 0x0a);                 /* ch52 DFS */
                assert(df2[0] == 0);
                if (!expFcc[ci]) {
                    assert(d2[11] == 12 && d2[12] == 13);
                    assert(df2[11] == 0x02 && df2[12] == 0x02);
                }
            }
            for (uint8_t enc = 0; enc < 2; enc++) {
                for (uint8_t idx = 0; idx < 2; idx++) {
                    const uint8_t *ct = 0;
                    uint32_t ctl = 0;
                    assert(mwx7925PwrClcFindTable(clc, clcLen, idx, enc,
                                                  &ct, &ctl));
                    static const uint8_t ccs[6][2] = {
                        { 'U', 'S' }, { 'C', 'A' }, { 'C', 'N' },
                        { 'D', 'E' }, { 'J', 'P' }, { 'G', 'B' }
                    };
                    for (size_t ci = 0; ci < 6; ci++) {
                        uint8_t r[8];
                        assert(mwx7925PwrClcFindRule(ct, ctl, ccs[ci], r));
                        assert(r[0] == ccs[ci][0] && r[1] == ccs[ci][1]);
                        uint32_t sOff = 0, sLen = 0;
                        assert(mwx7925PwrClcSegmentBounds(ct, ctl, r[4],
                                                          &sOff, &sLen));
                        assert(sLen > 0 && sLen <= 2048);
                        assert(sOff + sLen <= ctl - 16u);
                        uint8_t rq[MWX7925_PWR_CLC_REQ_HDR_BYTES +
                                    MWX7925_PWR_CLC_MAX_SEGMENT];
                        int32_t rqLen = mwx7925PwrBuildClcReq(rq, sizeof(rq),
                                                              ct, ctl, r, 1,
                                                              idx);
                        assert(rqLen == (int32_t)(84u + sLen));
                        assert(mwx7925GetLe16(rq + 4) == 3);
                        assert(mwx7925GetLe16(rq + 6) ==
                               (uint16_t)(rqLen - 4));
                        assert(rq[8] == ct[5]);
                        assert(mwx7925GetLe16(rq + 10) == (uint16_t)sLen);
                        assert(rq[12] == idx && rq[13] == 1);
                        assert(rq[16] == ccs[ci][0] &&
                               rq[17] == ccs[ci][1]);
                        assert(rq[18] == r[2] && rq[19] == r[3]);
                        assert(memcmp(rq + 84, ct + 16 + sOff, sLen) == 0);
                    }
                    const uint8_t qq[2] = { 'Q', 'Q' };
                    uint8_t rq0[8];
                    assert(!mwx7925PwrClcFindRule(ct, ctl, qq, rq0));
                    assert(mwx7925PwrClcFindRule(ct, ctl, zz, rq0));
                    assert(rq0[0] == '0' && rq0[1] == '0');
                }
            }
        }
        /* No CLC region when type isn't CLC. */
        {
            std::vector<uint8_t> bad(clc, clc + clcLen);
            size_t regOff = ramLen - MWX7925_FW_TRAILER_SIZE -
                            5u * MWX7925_FW_REGION_SIZE + 4u * MWX7925_FW_REGION_SIZE + 25u;
            (void)regOff;
            std::vector<uint8_t> badRam(ram.begin(), ram.end());
            size_t typOff = ramLen - MWX7925_FW_TRAILER_SIZE -
                            5u * MWX7925_FW_REGION_SIZE + 4u * MWX7925_FW_REGION_SIZE + 25u;
            assert(badRam[typOff] == 2u);
            badRam[typOff] = 1u;
            const uint8_t *bc = 0;
            uint32_t bl = 0;
            assert(!mwx7925FwFindClcRegion(badRam.data(), (uint32_t)badRam.size(),
                                           &bc, &bl));
            (void)bad;
        }
    }

printf("MWX_7925_FW_REAL_TEST_OK patch=%u ram=%u regions=%u ops=%u\n",
           patchLen, ramLen, 5u, expectedOps);
    return 0;
}
