/*
 * Mwx7925Fw.h — P10 Connac3 (MT7925) firmware image parsing helpers.
 *
 * MT7925 uses the standard connac2 firmware formats:
 *   - patch file: struct mt76_connac2_patch_hdr + N * patch_sec (BE fields)
 *   - RAM file:   concatenated region data + N * fw_region (LE) + trailer
 * Cross-checked against Linux mt76_connac_mcu.h (structs/flags),
 * mt76_connac_mcu.c (mt76_connac2_patch_check, load_patch, fw_check,
 * send_ram_firmware, get_data_mode, gen_dl_mode), mt792x_core.c
 * (mt792x_load_firmware) and OpenBSD if_mwxreg.h/if_mwx.c
 * (mwx_patch_hdr/mwx_patch_sec/mwx_fw_trailer/mwx_fw_region).
 *
 * Note: Linux mt76_connac3_multi_header_v2_* is only used for the MT7928
 * CBMCU patch, not for MT7925.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Fw_h
#define Mwx7925Fw_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

/* ---- wire struct sizes / header layout -------------------------------- */
#define MWX7925_PATCH_HDR_SIZE          96u
#define MWX7925_PATCH_SEC_SIZE          64u
#define MWX7925_FW_TRAILER_SIZE         36u
#define MWX7925_FW_REGION_SIZE          40u

/* ---- patch header / section flags ------------------------------------- */
#define MWX7925_PATCH_SEC_NOT_SUPPORT   0xffffffffu
#define MWX7925_PATCH_SEC_TYPE_MASK     0x0000ffffu
#define MWX7925_PATCH_SEC_TYPE_INFO     0x00000002u
#define MWX7925_PATCH_SEC_ENC_TYPE_MASK 0xff000000u
#define MWX7925_PATCH_SEC_ENC_TYPE_PLAIN    0x00u
#define MWX7925_PATCH_SEC_ENC_TYPE_AES      0x01u
#define MWX7925_PATCH_SEC_ENC_TYPE_SCRAMBLE 0x02u
#define MWX7925_PATCH_SEC_ENC_AES_KEY_MASK  0x000000ffu
#define MWX7925_PATCH_SEC_ENC_SCRAMBLE_INFO_MASK 0x0000ffffu

/* ---- region feature_set bits ------------------------------------------ */
#define MWX7925_FW_FEATURE_SET_ENCRYPT   (1u << 0)
#define MWX7925_FW_FEATURE_KEY_IDX_MASK  (3u << 1)   /* GENMASK(2,1) */
#define MWX7925_FW_FEATURE_ENCRY_MODE    (1u << 4)
#define MWX7925_FW_FEATURE_OVERRIDE_ADDR (1u << 5)
#define MWX7925_FW_FEATURE_NON_DL        (1u << 6)
#define MWX7925_FW_TYPE_CLC              2u

/* ---- MCU download mode bits ------------------------------------------- */
#define MWX7925_DL_MODE_ENCRYPT          (1u << 0)
#define MWX7925_DL_MODE_KEY_IDX_MASK     (3u << 1)   /* GENMASK(2,1) */
#define MWX7925_DL_MODE_RESET_SEC_IV     (1u << 3)
#define MWX7925_DL_MODE_WORKING_PDA_CR4  (1u << 4)
#define MWX7925_DL_MODE_VALID_RAM_ENTRY  (1u << 5)
#define MWX7925_DL_CONFIG_ENCRY_MODE_SEL (1u << 6)
#define MWX7925_DL_MODE_NEED_RSP         (1u << 31)

/* ---- FW_START_REQ option bits ----------------------------------------- */
#define MWX7925_FW_START_OVERRIDE        (1u << 0)
#define MWX7925_FW_START_WORKING_PDA_CR4 (1u << 2)
#define MWX7925_FW_START_WORKING_PDA_DSP (1u << 3)

/* MT_TOP_MISC2 bit polled after NIC_POWER_CTRL restart (Linux
 * mt76_connac_mcu_restart users; timeout only warns and download continues). */
#define MWX7925_TOP_MISC2_FW_PWR_ON      0x1u

#define MWX7925_FW_MCU_PATCH_ADDRESS     0x00200000u
#define MWX7925_FW_TARGET_ADDR_900000    0x00900000u
#define MWX7925_FW_TARGET_ADDR_E0002800  0xe0002800u

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925PatchHdrDesc {
    uint32_t patchVer;
    uint32_t subsys;
    uint32_t feature;
    uint32_t nRegion;
    uint32_t crc;
    uint32_t rsv[11];
} MWX7925_PACKED;

struct Mwx7925PatchHdr {
    char buildDate[16];
    char platform[4];
    uint32_t hwSwVer;
    uint32_t patchVer;
    uint16_t checksum;
    uint16_t rsv;
    struct Mwx7925PatchHdrDesc desc;
} MWX7925_PACKED;

struct Mwx7925PatchSec {
    uint32_t type;
    uint32_t offs;
    uint32_t size;
    union {
        uint32_t spec[13];
        struct {
            uint32_t addr;
            uint32_t len;
            uint32_t secKeyIdx;
            uint32_t alignLen;
            uint32_t rsv[9];
        } info;
    } u;
} MWX7925_PACKED;

struct Mwx7925FwTrailer {
    uint8_t chipId;
    uint8_t ecoCode;
    uint8_t nRegion;
    uint8_t formatVer;
    uint8_t formatFlag;
    uint8_t rsv[2];
    char fwVer[10];
    char buildDate[15];
    uint32_t crc;
} MWX7925_PACKED;

struct Mwx7925FwRegion {
    uint32_t decompCrc;
    uint32_t decompLen;
    uint32_t decompBlkSz;
    uint8_t rsv[4];
    uint32_t addr;
    uint32_t len;
    uint8_t featureSet;
    uint8_t type;
    uint8_t rsv1[14];
} MWX7925_PACKED;

/* ---- big-endian helpers (patch header fields are __be32) -------------- */
static inline uint16_t
mwx7925GetBe16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t
mwx7925GetBe32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void
mwx7925FwCopyString(char *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = (char)src[i];
    dst[n] = '\0';
}

/* ---- patch file parsing ------------------------------------------------ */
struct Mwx7925PatchHdrInfo {
    char buildDate[17];
    char platform[5];
    uint32_t hwSwVer;
    uint32_t patchVer;
    uint16_t checksum;
    uint32_t descPatchVer;
    uint32_t descSubsys;
    uint32_t descFeature;
    uint32_t nRegion;
    uint32_t descCrc;
};

static inline bool
mwx7925FwParsePatchHdr(const uint8_t *buf, uint32_t len,
                       struct Mwx7925PatchHdrInfo *out)
{
    if (buf == 0 || out == 0 || len < MWX7925_PATCH_HDR_SIZE)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    mwx7925FwCopyString(out->buildDate, buf,
                        offsetof(struct Mwx7925PatchHdr, platform));
    mwx7925FwCopyString(out->platform,
                        buf + offsetof(struct Mwx7925PatchHdr, platform),
                        sizeof(((struct Mwx7925PatchHdr *)0)->platform));
    out->hwSwVer = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, hwSwVer));
    out->patchVer = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, patchVer));
    out->checksum = mwx7925GetBe16(
        buf + offsetof(struct Mwx7925PatchHdr, checksum));
    out->descPatchVer = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.patchVer));
    out->descSubsys = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.subsys));
    out->descFeature = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.feature));
    out->nRegion = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.nRegion));
    out->descCrc = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.crc));
    return true;
}

/*
 * Mirror Linux mt76_connac2_patch_check() plus the PATCH_SEC_TYPE_INFO
 * check done in load_patch(): header size, region table bounds, type and
 * payload range (offs/len) for every section.
 */
static inline bool
mwx7925FwValidatePatch(const uint8_t *buf, uint32_t len,
                       uint32_t *nRegionsOut)
{
    uint32_t n, i;
    if (buf == 0 || len < MWX7925_PATCH_HDR_SIZE)
        return false;
    n = mwx7925GetBe32(
        buf + offsetof(struct Mwx7925PatchHdr, desc.nRegion));
    if (n > (len - MWX7925_PATCH_HDR_SIZE) / MWX7925_PATCH_SEC_SIZE)
        return false;
    for (i = 0; i < n; i++) {
        const uint8_t *sec = buf + MWX7925_PATCH_HDR_SIZE +
                             i * MWX7925_PATCH_SEC_SIZE;
        uint32_t type = mwx7925GetBe32(sec);
        uint32_t offs = mwx7925GetBe32(sec + 4);
        uint32_t slen = mwx7925GetBe32(
            sec + offsetof(struct Mwx7925PatchSec, u.info.len));
        if ((type & MWX7925_PATCH_SEC_TYPE_MASK) !=
            MWX7925_PATCH_SEC_TYPE_INFO)
            return false;
        if (offs > len || slen > len - offs)
            return false;
    }
    if (nRegionsOut != 0)
        *nRegionsOut = n;
    return true;
}

struct Mwx7925PatchSecInfo {
    uint32_t type;
    uint32_t offs;
    uint32_t size;
    uint32_t addr;
    uint32_t len;
    uint32_t secKeyIdx;
    uint32_t alignLen;
};

static inline bool
mwx7925FwPatchSecParse(const uint8_t *buf, uint32_t len, uint32_t index,
                       struct Mwx7925PatchSecInfo *out)
{
    uint32_t n = 0;
    const uint8_t *sec;
    if (out == 0 || !mwx7925FwValidatePatch(buf, len, &n) || index >= n)
        return false;
    sec = buf + MWX7925_PATCH_HDR_SIZE + index * MWX7925_PATCH_SEC_SIZE;
    out->type = mwx7925GetBe32(sec);
    out->offs = mwx7925GetBe32(sec + 4);
    out->size = mwx7925GetBe32(sec + 8);
    out->addr = mwx7925GetBe32(
        sec + offsetof(struct Mwx7925PatchSec, u.info.addr));
    out->len = mwx7925GetBe32(
        sec + offsetof(struct Mwx7925PatchSec, u.info.len));
    out->secKeyIdx = mwx7925GetBe32(
        sec + offsetof(struct Mwx7925PatchSec, u.info.secKeyIdx));
    out->alignLen = mwx7925GetBe32(
        sec + offsetof(struct Mwx7925PatchSec, u.info.alignLen));
    return true;
}

/* Linux mt76_connac2_get_data_mode() for patch sections. */
static inline uint32_t
mwx7925FwPatchDataMode(uint32_t secKeyIdx)
{
    uint32_t mode = MWX7925_DL_MODE_NEED_RSP;
    if (secKeyIdx == MWX7925_PATCH_SEC_NOT_SUPPORT)
        return mode;
    switch (secKeyIdx & MWX7925_PATCH_SEC_ENC_TYPE_MASK) {
    case MWX7925_PATCH_SEC_ENC_TYPE_PLAIN << 24:
        break;
    case MWX7925_PATCH_SEC_ENC_TYPE_AES << 24:
        mode |= MWX7925_DL_MODE_ENCRYPT;
        mode |= ((secKeyIdx & MWX7925_PATCH_SEC_ENC_AES_KEY_MASK) << 1) &
                MWX7925_DL_MODE_KEY_IDX_MASK;
        mode |= MWX7925_DL_MODE_RESET_SEC_IV;
        break;
    case MWX7925_PATCH_SEC_ENC_TYPE_SCRAMBLE << 24:
        mode |= MWX7925_DL_MODE_ENCRYPT;
        mode |= MWX7925_DL_CONFIG_ENCRY_MODE_SEL;
        mode |= MWX7925_DL_MODE_RESET_SEC_IV;
        break;
    default:
        break;
    }
    return mode;
}

/* Linux mt76_connac_mcu_gen_dl_mode() (connac2/connac3 branch). */
static inline uint32_t
mwx7925FwRamDlMode(uint8_t featureSet, bool isWa)
{
    uint32_t mode = 0;
    if (featureSet & MWX7925_FW_FEATURE_SET_ENCRYPT)
        mode |= MWX7925_DL_MODE_ENCRYPT | MWX7925_DL_MODE_RESET_SEC_IV;
    if (featureSet & MWX7925_FW_FEATURE_ENCRY_MODE)
        mode |= MWX7925_DL_CONFIG_ENCRY_MODE_SEL;
    mode |= featureSet & MWX7925_FW_FEATURE_KEY_IDX_MASK;
    mode |= MWX7925_DL_MODE_NEED_RSP;
    if (isWa)
        mode |= MWX7925_DL_MODE_WORKING_PDA_CR4;
    return mode;
}

/* ---- RAM firmware trailer / regions ----------------------------------- */
struct Mwx7925FwTrailerInfo {
    uint8_t chipId;
    uint8_t ecoCode;
    uint8_t nRegion;
    uint8_t formatVer;
    uint8_t formatFlag;
    char fwVer[11];
    char buildDate[16];
    uint32_t crc;
};

static inline bool
mwx7925FwParseTrailer(const uint8_t *buf, uint32_t len,
                      struct Mwx7925FwTrailerInfo *out)
{
    const uint8_t *t;
    if (buf == 0 || out == 0 || len < MWX7925_FW_TRAILER_SIZE)
        return false;
    t = buf + len - MWX7925_FW_TRAILER_SIZE;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->chipId = t[0];
    out->ecoCode = t[1];
    out->nRegion = t[2];
    out->formatVer = t[3];
    out->formatFlag = t[4];
    mwx7925FwCopyString(out->fwVer,
                        t + offsetof(struct Mwx7925FwTrailer, fwVer), 10);
    mwx7925FwCopyString(out->buildDate,
                        t + offsetof(struct Mwx7925FwTrailer, buildDate), 15);
    out->crc = mwx7925GetLe32(t + offsetof(struct Mwx7925FwTrailer, crc));
    return true;
}

/*
 * Mirror Linux mt76_connac2_fw_check(): trailer present, region table fits
 * before the trailer, and the sum of all region lengths fits in the data
 * area before the region table.
 */
static inline bool
mwx7925FwValidateRam(const uint8_t *buf, uint32_t len,
                     uint8_t *nRegionsOut, uint32_t *dataBytesOut)
{
    const uint8_t *t;
    uint32_t n, avail, total = 0, i;
    if (buf == 0 || len < MWX7925_FW_TRAILER_SIZE)
        return false;
    t = buf + len - MWX7925_FW_TRAILER_SIZE;
    n = t[2];
    avail = len - MWX7925_FW_TRAILER_SIZE;
    if (n > avail / MWX7925_FW_REGION_SIZE)
        return false;
    avail -= n * MWX7925_FW_REGION_SIZE;
    for (i = 0; i < n; i++) {
        const uint8_t *reg = buf + avail + i * MWX7925_FW_REGION_SIZE;
        uint32_t rlen = mwx7925GetLe32(
            reg + offsetof(struct Mwx7925FwRegion, len));
        if (rlen > avail - total)
            return false;
        total += rlen;
    }
    if (nRegionsOut != 0)
        *nRegionsOut = (uint8_t)n;
    if (dataBytesOut != 0)
        *dataBytesOut = total;
    return true;
}

struct Mwx7925FwRegionInfo {
    uint32_t decompCrc;
    uint32_t decompLen;
    uint32_t decompBlkSz;
    uint32_t addr;
    uint32_t len;
    uint8_t featureSet;
    uint8_t type;
    uint32_t dataOffset;    /* cumulative offset of this region in file data */
};

static inline bool
mwx7925FwRamRegion(const uint8_t *buf, uint32_t len, uint32_t index,
                   struct Mwx7925FwRegionInfo *out)
{
    uint8_t n = 0;
    uint32_t avail, i, dataOffset = 0;
    const uint8_t *reg;
    if (out == 0 || !mwx7925FwValidateRam(buf, len, &n, 0) || index >= n)
        return false;
    avail = len - MWX7925_FW_TRAILER_SIZE - (uint32_t)n * MWX7925_FW_REGION_SIZE;
    for (i = 0; i < index; i++) {
        const uint8_t *prev = buf + avail + i * MWX7925_FW_REGION_SIZE;
        dataOffset += mwx7925GetLe32(
            prev + offsetof(struct Mwx7925FwRegion, len));
    }
    reg = buf + avail + index * MWX7925_FW_REGION_SIZE;
    out->decompCrc = mwx7925GetLe32(
        reg + offsetof(struct Mwx7925FwRegion, decompCrc));
    out->decompLen = mwx7925GetLe32(
        reg + offsetof(struct Mwx7925FwRegion, decompLen));
    out->decompBlkSz = mwx7925GetLe32(
        reg + offsetof(struct Mwx7925FwRegion, decompBlkSz));
    out->addr = mwx7925GetLe32(
        reg + offsetof(struct Mwx7925FwRegion, addr));
    out->len = mwx7925GetLe32(
        reg + offsetof(struct Mwx7925FwRegion, len));
    out->featureSet = reg[offsetof(struct Mwx7925FwRegion, featureSet)];
    out->type = reg[offsetof(struct Mwx7925FwRegion, type)];
    out->dataOffset = dataOffset;
    return true;
}

/*
 * Compute FW_START_REQ override address and option (Linux send_ram_firmware):
 * NON_DL regions are skipped before override handling.
 */
static inline bool
mwx7925FwRamStartParams(const uint8_t *buf, uint32_t len,
                        uint32_t *overrideOut, uint32_t *optionOut)
{
    uint8_t n = 0;
    uint32_t i, override = 0;
    if (!mwx7925FwValidateRam(buf, len, &n, 0))
        return false;
    for (i = 0; i < n; i++) {
        struct Mwx7925FwRegionInfo ri;
        if (!mwx7925FwRamRegion(buf, len, i, &ri))
            return false;
        if (ri.featureSet & MWX7925_FW_FEATURE_NON_DL)
            continue;
        if (ri.featureSet & MWX7925_FW_FEATURE_OVERRIDE_ADDR)
            override = ri.addr;
    }
    if (overrideOut != 0)
        *overrideOut = override;
    if (optionOut != 0)
        *optionOut = override ? MWX7925_FW_START_OVERRIDE : 0u;
    return true;
}

/*
 * Locate the NON_DL CLC region (feature_set NON_DL, type 2) in a validated
 * RAM firmware image; returns a pointer into buf and its length.  Mirrors
 * Linux mt7925_load_clc() / mt7925-macos clcRegion().
 */
static inline bool
mwx7925FwFindClcRegion(const uint8_t *buf, uint32_t len,
                       const uint8_t **dataOut, uint32_t *lenOut)
{
    uint8_t n = 0;
    uint32_t i;
    if (buf == 0 || !mwx7925FwValidateRam(buf, len, &n, 0))
        return false;
    for (i = 0; i < n; i++) {
        struct Mwx7925FwRegionInfo ri;
        if (!mwx7925FwRamRegion(buf, len, i, &ri))
            return false;
        if ((ri.featureSet & MWX7925_FW_FEATURE_NON_DL) &&
            ri.type == MWX7925_FW_TYPE_CLC) {
            if (dataOut != 0)
                *dataOut = buf + ri.dataOffset;
            if (lenOut != 0)
                *lenOut = ri.len;
            return true;
        }
    }
    return false;
}

/* ---- MCU request helpers ---------------------------------------------- */
/*
 * Linux mt76_connac_mcu_init_download(): PATCH_START_REQ for the special
 * patch/section target addresses on MT7925 (0x200000, 0x900000, 0xe0002800),
 * otherwise TARGET_ADDRESS_LEN_REQ.
 */
static inline bool
mwx7925FwIsPatchStartAddr(uint32_t addr)
{
    return addr == MWX7925_FW_MCU_PATCH_ADDRESS ||
           addr == MWX7925_FW_TARGET_ADDR_900000 ||
           addr == MWX7925_FW_TARGET_ADDR_E0002800;
}

static inline uint32_t
mwx7925FwInitDownloadCmd(uint32_t addr)
{
    return MWX7925_MCU_CMD(mwx7925FwIsPatchStartAddr(addr) ?
        MWX7925_MCU_CMD_PATCH_START_REQ :
        MWX7925_MCU_CMD_TARGET_ADDRESS_LEN_REQ);
}

static inline void
mwx7925FwFillInitDownloadReq(uint8_t *dst, uint32_t addr, uint32_t len,
                             uint32_t mode)
{
    mwx7925PutLe32(dst + 0, addr);
    mwx7925PutLe32(dst + 4, len);
    mwx7925PutLe32(dst + 8, mode);
}

static inline void
mwx7925FwFillStartReq(uint8_t *dst, uint32_t addr, uint32_t option)
{
    mwx7925PutLe32(dst + 0, option);
    mwx7925PutLe32(dst + 4, addr);
}

static inline void
mwx7925FwFillPatchFinishReq(uint8_t *dst)
{
    mwx7925PutLe32(dst, 0); /* check_crc = 0, reserved[3] = 0 */
}

static inline void
mwx7925FwFillPatchSemReq(uint8_t *dst, bool get)
{
    mwx7925PutLe32(dst, get ? 1u : 0u); /* PATCH_SEM_GET / RELEASE */
}

#endif /* Mwx7925Fw_h */
