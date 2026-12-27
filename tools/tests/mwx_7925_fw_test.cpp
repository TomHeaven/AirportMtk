#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Fw.h"

static void putBe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static void putBe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

int main()
{
    static_assert(sizeof(struct Mwx7925PatchHdr) == 96, "patch hdr");
    static_assert(sizeof(struct Mwx7925PatchSec) == 64, "patch sec");
    static_assert(sizeof(struct Mwx7925FwTrailer) == 36, "fw trailer");
    static_assert(sizeof(struct Mwx7925FwRegion) == 40, "fw region");
    static_assert(offsetof(struct Mwx7925PatchHdr, desc) == 32, "desc off");
    static_assert(offsetof(struct Mwx7925PatchHdr, desc.nRegion) == 44,
                  "n_region off");
    static_assert(offsetof(struct Mwx7925PatchHdr, desc.crc) == 48,
                  "desc crc off");
    static_assert(offsetof(struct Mwx7925PatchSec, u.info.addr) == 12,
                  "sec addr off");
    static_assert(offsetof(struct Mwx7925PatchSec, u.info.secKeyIdx) == 20,
                  "sec key off");
    static_assert(offsetof(struct Mwx7925FwTrailer, fwVer) == 7, "fw_ver");
    static_assert(offsetof(struct Mwx7925FwTrailer, crc) == 32, "trailer crc");
    static_assert(offsetof(struct Mwx7925FwRegion, addr) == 16, "reg addr");
    static_assert(offsetof(struct Mwx7925FwRegion, featureSet) == 24,
                  "reg feature_set");

    assert(MWX7925_PATCH_HDR_SIZE == 96 &&
           MWX7925_PATCH_SEC_SIZE == 64 &&
           MWX7925_FW_TRAILER_SIZE == 36 &&
           MWX7925_FW_REGION_SIZE == 40);
    assert(MWX7925_FW_FEATURE_SET_ENCRYPT == 0x01 &&
           MWX7925_FW_FEATURE_KEY_IDX_MASK == 0x06 &&
           MWX7925_FW_FEATURE_ENCRY_MODE == 0x10 &&
           MWX7925_FW_FEATURE_OVERRIDE_ADDR == 0x20 &&
           MWX7925_FW_FEATURE_NON_DL == 0x40);
    assert(MWX7925_DL_MODE_ENCRYPT == 0x01 &&
           MWX7925_DL_MODE_KEY_IDX_MASK == 0x06 &&
           MWX7925_DL_MODE_RESET_SEC_IV == 0x08 &&
           MWX7925_DL_MODE_WORKING_PDA_CR4 == 0x10 &&
           MWX7925_DL_CONFIG_ENCRY_MODE_SEL == 0x40 &&
           MWX7925_DL_MODE_NEED_RSP == 0x80000000u);

    // ---- synthetic patch image: hdr(96) + 2 secs(128) + data(24) ----
    uint8_t patch[248];
    memset(patch, 0, sizeof(patch));
    memcpy(patch, "2026-12-26 10:00", 16);
    memcpy(patch + 16, "7925", 4);
    putBe32(patch + 20, 0x00010002u);
    putBe32(patch + 24, 0x20261226u);
    putBe16(patch + 28, 0x1234u);
    putBe32(patch + 32, 0x01020304u);
    putBe32(patch + 36, 0x55667788u);
    putBe32(patch + 40, 0xaabbccddu);
    putBe32(patch + 44, 2);
    putBe32(patch + 48, 0xdeadbeefu);

    uint8_t *s0 = patch + 96;
    putBe32(s0 + 0, 2);       // type INFO
    putBe32(s0 + 4, 224);     // offs
    putBe32(s0 + 8, 16);      // size
    putBe32(s0 + 12, 0x00200000u);
    putBe32(s0 + 16, 16);
    putBe32(s0 + 20, 0);      // sec_key_idx plain
    putBe32(s0 + 24, 16);
    uint8_t *s1 = patch + 160;
    putBe32(s1 + 0, 2);
    putBe32(s1 + 4, 240);
    putBe32(s1 + 8, 8);
    putBe32(s1 + 12, 0x00900000u);
    putBe32(s1 + 16, 8);
    putBe32(s1 + 20, 0xffffffffu);
    putBe32(s1 + 24, 8);
    for (int i = 0; i < 24; i++)
        patch[224 + i] = (uint8_t)(0xa0 + i);

    struct Mwx7925PatchHdrInfo hi;
    memset(&hi, 0, sizeof(hi));
    assert(mwx7925FwParsePatchHdr(patch, 95, &hi) == false);
    assert(mwx7925FwParsePatchHdr(patch, sizeof(patch), &hi) == true);
    assert(strcmp(hi.buildDate, "2026-12-26 10:00") == 0);
    assert(strcmp(hi.platform, "7925") == 0);
    assert(hi.hwSwVer == 0x00010002u && hi.patchVer == 0x20261226u);
    assert(hi.checksum == 0x1234u);
    assert(hi.descPatchVer == 0x01020304u &&
           hi.descSubsys == 0x55667788u &&
           hi.descFeature == 0xaabbccddu &&
           hi.nRegion == 2 && hi.descCrc == 0xdeadbeefu);

    uint32_t nreg = 0;
    assert(mwx7925FwValidatePatch(patch, 95, &nreg) == false);
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == true);
    assert(nreg == 2);

    struct Mwx7925PatchSecInfo si;
    memset(&si, 0, sizeof(si));
    assert(mwx7925FwPatchSecParse(patch, sizeof(patch), 0, &si) == true);
    assert(si.type == 2 && si.offs == 224 && si.size == 16);
    assert(si.addr == 0x00200000u && si.len == 16 &&
           si.secKeyIdx == 0 && si.alignLen == 16);
    assert(mwx7925FwPatchSecParse(patch, sizeof(patch), 1, &si) == true);
    assert(si.type == 2 && si.offs == 240 && si.size == 8);
    assert(si.addr == 0x00900000u && si.len == 8 &&
           si.secKeyIdx == 0xffffffffu && si.alignLen == 8);
    assert(mwx7925FwPatchSecParse(patch, sizeof(patch), 2, &si) == false);

    // Validate rejects bad type / out-of-range offs / len / n_region.
    putBe32(patch + 96, 3); // bad type
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == false);
    putBe32(patch + 96, 2);
    putBe32(patch + 100, 249); // offs > len
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == false);
    putBe32(patch + 100, 224);
    putBe32(patch + 112, 25); // offs+len > 248
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == false);
    putBe32(patch + 112, 16);
    putBe32(patch + 44, 3); // table needs 3*64 > 152 available
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == false);
    putBe32(patch + 44, 2);
    assert(mwx7925FwValidatePatch(patch, sizeof(patch), &nreg) == true);
    assert(mwx7925FwValidatePatch(0, 248, &nreg) == false);

    // Patch section data mode (Linux mt76_connac2_get_data_mode).
    assert(mwx7925FwPatchDataMode(0xffffffffu) == 0x80000000u);
    assert(mwx7925FwPatchDataMode(0x00000000u) == 0x80000000u);
    assert(mwx7925FwPatchDataMode(0x00001234u) == 0x80000000u);
    assert(mwx7925FwPatchDataMode(0x01000000u) == 0x80000009u);
    assert(mwx7925FwPatchDataMode(0x01000002u) == 0x8000000du);
    assert(mwx7925FwPatchDataMode(0x01000003u) == 0x8000000fu);
    assert(mwx7925FwPatchDataMode(0x02000000u) == 0x80000049u);
    assert(mwx7925FwPatchDataMode(0x03000000u) == 0x80000000u);

    // RAM region data mode (Linux mt76_connac_mcu_gen_dl_mode).
    assert(mwx7925FwRamDlMode(0x00, false) == 0x80000000u);
    assert(mwx7925FwRamDlMode(0x01, false) == 0x80000009u);
    assert(mwx7925FwRamDlMode(0x02, false) == 0x80000002u);
    assert(mwx7925FwRamDlMode(0x06, false) == 0x80000006u);
    assert(mwx7925FwRamDlMode(0x10, false) == 0x80000040u);
    assert(mwx7925FwRamDlMode(0x17, false) == 0x8000004fu);
    assert(mwx7925FwRamDlMode(0x17, true) == 0x8000005fu);
    assert(mwx7925FwRamDlMode(0x60, false) == 0x80000000u);

    // ---- synthetic RAM image: data(28) + 3 regions(120) + trailer(36) ----
    uint8_t ram[184];
    memset(ram, 0, sizeof(ram));
    for (int i = 0; i < 28; i++)
        ram[i] = (uint8_t)(0x10 + i);
    uint8_t *r0 = ram + 28;
    mwx7925PutLe32(r0 + 0, 0x11111111u);
    mwx7925PutLe32(r0 + 4, 0x10u);
    mwx7925PutLe32(r0 + 8, 0x1000u);
    mwx7925PutLe32(r0 + 16, 0x00100000u);
    mwx7925PutLe32(r0 + 20, 16);
    r0[24] = 0x01; // ENCRYPT
    r0[25] = 0x00;
    uint8_t *r1 = ram + 68;
    mwx7925PutLe32(r1 + 16, 0x00200000u);
    mwx7925PutLe32(r1 + 20, 8);
    r1[24] = 0x60; // OVERRIDE_ADDR | NON_DL (non-dl skips override)
    r1[25] = 0x01;
    uint8_t *r2 = ram + 108;
    mwx7925PutLe32(r2 + 16, 0x00300000u);
    mwx7925PutLe32(r2 + 20, 4);
    r2[24] = 0x20; // OVERRIDE_ADDR
    r2[25] = 0x02;
    uint8_t *tr = ram + 148;
    tr[0] = 0x05;
    tr[1] = 0x01;
    tr[2] = 3;
    tr[3] = 0x02;
    tr[4] = 0x01;
    memcpy(tr + 7, "20261202", 8);
    memcpy(tr + 17, "2026-12-02 12:3", 15);
    mwx7925PutLe32(tr + 32, 0x12345678u);

    struct Mwx7925FwTrailerInfo ti;
    memset(&ti, 0, sizeof(ti));
    assert(mwx7925FwParseTrailer(ram, 35, &ti) == false);
    assert(mwx7925FwParseTrailer(ram, sizeof(ram), &ti) == true);
    assert(ti.chipId == 0x05 && ti.ecoCode == 0x01 && ti.nRegion == 3);
    assert(ti.formatVer == 0x02 && ti.formatFlag == 0x01);
    assert(strcmp(ti.fwVer, "20261202") == 0);
    assert(strcmp(ti.buildDate, "2026-12-02 12:3") == 0);
    assert(ti.crc == 0x12345678u);

    uint8_t n = 0;
    uint32_t dataBytes = 0;
    assert(mwx7925FwValidateRam(ram, 35, &n, &dataBytes) == false);
    assert(mwx7925FwValidateRam(ram, sizeof(ram), &n, &dataBytes) == true);
    assert(n == 3 && dataBytes == 28);

    struct Mwx7925FwRegionInfo ri;
    memset(&ri, 0, sizeof(ri));
    assert(mwx7925FwRamRegion(ram, sizeof(ram), 0, &ri) == true);
    assert(ri.decompCrc == 0x11111111u && ri.decompLen == 0x10 &&
           ri.decompBlkSz == 0x1000);
    assert(ri.addr == 0x00100000u && ri.len == 16);
    assert(ri.featureSet == 0x01 && ri.type == 0x00 && ri.dataOffset == 0);
    assert(mwx7925FwRamRegion(ram, sizeof(ram), 1, &ri) == true);
    assert(ri.addr == 0x00200000u && ri.len == 8 &&
           ri.featureSet == 0x60 && ri.type == 0x01 && ri.dataOffset == 16);
    assert(mwx7925FwRamRegion(ram, sizeof(ram), 2, &ri) == true);
    assert(ri.addr == 0x00300000u && ri.len == 4 &&
           ri.featureSet == 0x20 && ri.type == 0x02 && ri.dataOffset == 24);
    assert(mwx7925FwRamRegion(ram, sizeof(ram), 3, &ri) == false);

    uint32_t override = 0, option = 0;
    assert(mwx7925FwRamStartParams(ram, sizeof(ram), &override, &option));
    assert(override == 0x00300000u && option == MWX7925_FW_START_OVERRIDE);
    r2[24] = 0x60; // both override + non-dl -> ignored
    assert(mwx7925FwRamStartParams(ram, sizeof(ram), &override, &option));
    assert(override == 0 && option == 0);
    r2[24] = 0x00;
    assert(mwx7925FwRamStartParams(ram, sizeof(ram), &override, &option));
    assert(override == 0 && option == 0);
    r2[24] = 0x20;

    tr[2] = 4; // region table (4*40=160) > 148 available
    assert(mwx7925FwValidateRam(ram, sizeof(ram), &n, &dataBytes) == false);
    tr[2] = 3;
    mwx7925PutLe32(r0 + 20, 0x100u); // region0 len exceeds data area
    assert(mwx7925FwValidateRam(ram, sizeof(ram), &n, &dataBytes) == false);
    mwx7925PutLe32(r0 + 20, 16);
    assert(mwx7925FwValidateRam(ram, sizeof(ram), &n, &dataBytes) == true);

    // ---- MCU request helpers ----
    assert(mwx7925FwInitDownloadCmd(0x00200000u) ==
           MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_START_REQ));
    assert(mwx7925FwInitDownloadCmd(0x00900000u) == 0x05u);
    assert(mwx7925FwInitDownloadCmd(0xe0002800u) == 0x05u);
    assert(mwx7925FwInitDownloadCmd(0x00100000u) == 0x01u);
    assert(mwx7925FwInitDownloadCmd(0x00000000u) == 0x01u);

    uint8_t req[12];
    memset(req, 0, sizeof(req));
    mwx7925FwFillInitDownloadReq(req, 0x00200000u, 0x1000u, 0x80000009u);
    assert(mwx7925GetLe32(req + 0) == 0x00200000u);
    assert(mwx7925GetLe32(req + 4) == 0x1000u);
    assert(mwx7925GetLe32(req + 8) == 0x80000009u);
    memset(req, 0xee, sizeof(req));
    mwx7925FwFillStartReq(req, 0x00300000u, MWX7925_FW_START_OVERRIDE);
    assert(mwx7925GetLe32(req + 0) == 0x1u);
    assert(mwx7925GetLe32(req + 4) == 0x00300000u);
    memset(req, 0xee, sizeof(req));
    mwx7925FwFillPatchFinishReq(req);
    assert(mwx7925GetLe32(req) == 0);
    mwx7925FwFillPatchSemReq(req, true);
    assert(mwx7925GetLe32(req) == 1);
    mwx7925FwFillPatchSemReq(req, false);
    assert(mwx7925GetLe32(req) == 0);

    printf("MWX_7925_FW_TEST_OK\n");
    return 0;
}
