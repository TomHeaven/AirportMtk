/*
 * Mwx7925Cap.h — P10 Connac3 (MT7925) NIC capability response helpers.
 *
 * Cross-checked against Linux mt7925_mcu.c (mt7925_mcu_get_nic_capability,
 * mt7925_mcu_parse_phy_cap, mt7925_mcu_parse_eml_cap, mt7925_mcu_chip_config)
 * and OpenBSD mt7925_mcu_get_nic_capability.  MT7925 uses the UNI
 * CHIP_CONFIG/NIC_CAPA command; the response payload is:
 *   struct mt76_connac_cap_hdr { __le16 n_element; u8 rsv[2]; }
 *   followed by n_element TLVs:
 *   struct tlv { __le16 tag; __le16 len; u8 data[]; }  (len includes header)
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Cap_h
#define Mwx7925Cap_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

#define MWX7925_CAP_HDR_SIZE            4u
#define MWX7925_CAP_TLV_HDR_SIZE        4u
#define MWX7925_CAP_PHY_MIN_SIZE        11u /* through hw_path */
#define MWX7925_CAP_PHY_SIZE            13u /* + he, eht */
#define MWX7925_CAP_EML_MIN_SIZE        6u  /* rsv[4] + eml_cap */
#define MWX7925_CAP_EML_SIZE            12u
#define MWX7925_CAP_CHIP_CAP_SIZE       8u

/* UNI_CHIP_CONFIG_NIC_CAPA request (tag 3, 8-byte payload, len=4) */
#define MWX7925_CAP_UNI_CHIP_CONFIG_NIC_CAPA 0x0003u

/* MT_NIC_CAP_* TLV tags (Linux mt76_connac_mcu.h / OpenBSD) */
#define MWX7925_NIC_CAP_TX_RESOURCE      0x00u
#define MWX7925_NIC_CAP_TX_EFUSE_ADDR    0x01u
#define MWX7925_NIC_CAP_COEX             0x02u
#define MWX7925_NIC_CAP_SINGLE_SKU       0x03u
#define MWX7925_NIC_CAP_CSUM_OFFLOAD     0x04u
#define MWX7925_NIC_CAP_HW_VER           0x05u
#define MWX7925_NIC_CAP_SW_VER           0x06u
#define MWX7925_NIC_CAP_MAC_ADDR         0x07u
#define MWX7925_NIC_CAP_PHY              0x08u
#define MWX7925_NIC_CAP_MAC              0x09u
#define MWX7925_NIC_CAP_FRAME_BUF        0x0au
#define MWX7925_NIC_CAP_BEAM_FORM        0x0bu
#define MWX7925_NIC_CAP_LOCATION         0x0cu
#define MWX7925_NIC_CAP_MUMIMO           0x0du
#define MWX7925_NIC_CAP_BUFFER_MODE_INFO 0x0eu
#define MWX7925_NIC_CAP_HW_ADIE_VERSION  0x14u
#define MWX7925_NIC_CAP_ANTSWP           0x16u
#define MWX7925_NIC_CAP_WFDMA_REALLOC    0x17u
#define MWX7925_NIC_CAP_6G               0x18u
#define MWX7925_NIC_CAP_CHIP_CAP         0x20u
#define MWX7925_NIC_CAP_EML_CAP          0x22u

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925CapHdr {
    uint16_t nElement;
    uint8_t rsv[2];
} MWX7925_PACKED;

struct Mwx7925CapTlvHdr {
    uint16_t tag;
    uint16_t len;   /* total TLV size including this 4-byte header */
} MWX7925_PACKED;

struct Mwx7925NicCapPhy {
    uint8_t ht;
    uint8_t vht;
    uint8_t band5g;
    uint8_t maxBw;
    uint8_t nss;
    uint8_t dbdc;
    uint8_t txLdpc;
    uint8_t rxLdpc;
    uint8_t txStbc;
    uint8_t rxStbc;
    uint8_t hwPath;
    uint8_t he;
    uint8_t eht;
} MWX7925_PACKED;

struct Mwx7925NicCapEml {
    uint8_t rsv[4];
    uint16_t emlCap;
    uint8_t rsv2[6];
} MWX7925_PACKED;

static inline uint64_t
mwx7925GetLe64(const uint8_t *p)
{
    return (uint64_t)mwx7925GetLe32(p) |
           ((uint64_t)mwx7925GetLe32(p + 4) << 32);
}

/* Antenna mask = BIT(nss) - 1 (Linux mt7925_mcu_parse_phy_cap). */
static inline uint8_t
mwx7925NicCapAntennaMask(uint8_t nss)
{
    if (nss == 0)
        return 0;
    if (nss >= 8)
        return 0xffu;
    return (uint8_t)((1u << nss) - 1u);
}

/* Fill the 8-byte UNI CHIP_CONFIG NIC_CAPA request payload. */
static inline void
mwx7925CapFillNicCapaReq(uint8_t *dst)
{
    mwx7925McuZero(dst, 8u);
    mwx7925PutLe16(dst + 4, MWX7925_CAP_UNI_CHIP_CONFIG_NIC_CAPA);
    mwx7925PutLe16(dst + 6, 4u);
}

struct Mwx7925NicCapInfo {
    bool has6g;
    uint8_t sixG;
    bool hasMacAddr;
    uint8_t macAddr[6];
    bool hasPhy;
    uint8_t ht;
    uint8_t vht;
    uint8_t band5g;
    uint8_t maxBw;
    uint8_t nss;
    uint8_t dbdc;
    uint8_t txLdpc;
    uint8_t rxLdpc;
    uint8_t txStbc;
    uint8_t rxStbc;
    uint8_t hwPath;
    uint8_t he;
    uint8_t eht;
    uint8_t antennaMask;
    bool hasChipCap;
    uint64_t chipCap;
    bool hasEmlCap;
    uint16_t emlCap;
    uint16_t tlvCount;
    bool truncated;     /* malformed/short TLV stopped iteration */
};

/*
 * Parse the NIC_CAPA response payload.  Returns false only when buf is
 * shorter than the 4-byte capability header; malformed TLVs stop iteration
 * like Linux (out->truncated = true) while preserving fields parsed so far.
 */
static inline bool
mwx7925ParseNicCap(const uint8_t *buf, uint32_t len,
                   struct Mwx7925NicCapInfo *out)
{
    uint32_t off = MWX7925_CAP_HDR_SIZE;
    uint16_t n, i;

    if (buf == 0 || out == 0)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    if (len < MWX7925_CAP_HDR_SIZE)
        return false;
    n = mwx7925GetLe16(buf);

    for (i = 0; i < n; i++) {
        uint16_t tag, tlvLen;
        uint32_t dataLen;
        const uint8_t *data;
        if (len - off < MWX7925_CAP_TLV_HDR_SIZE) {
            out->truncated = true;
            break;
        }
        tag = mwx7925GetLe16(buf + off);
        tlvLen = mwx7925GetLe16(buf + off + 2);
        if (tlvLen < MWX7925_CAP_TLV_HDR_SIZE ||
            (uint32_t)tlvLen > len - off) {
            out->truncated = true;
            break;
        }
        data = buf + off + MWX7925_CAP_TLV_HDR_SIZE;
        dataLen = (uint32_t)tlvLen - MWX7925_CAP_TLV_HDR_SIZE;
        out->tlvCount++;

        switch (tag) {
        case MWX7925_NIC_CAP_6G:
            if (dataLen >= 1u) {
                out->has6g = true;
                out->sixG = data[0] ? 1u : 0u;
            }
            break;
        case MWX7925_NIC_CAP_MAC_ADDR:
            if (dataLen >= 6u) {
                out->hasMacAddr = true;
                mwx7925McuCopy(out->macAddr, data, 6u);
            }
            break;
        case MWX7925_NIC_CAP_PHY:
            if (dataLen >= MWX7925_CAP_PHY_MIN_SIZE) {
                out->hasPhy = true;
                out->ht = data[0];
                out->vht = data[1];
                out->band5g = data[2];
                out->maxBw = data[3];
                out->nss = data[4];
                out->dbdc = data[5];
                out->txLdpc = data[6];
                out->rxLdpc = data[7];
                out->txStbc = data[8];
                out->rxStbc = data[9];
                out->hwPath = data[10];
                out->he = (dataLen >= 12u) ? data[11] : 0;
                out->eht = (dataLen >= 13u) ? data[12] : 0;
                out->antennaMask = mwx7925NicCapAntennaMask(out->nss);
            }
            break;
        case MWX7925_NIC_CAP_CHIP_CAP:
            if (dataLen >= MWX7925_CAP_CHIP_CAP_SIZE) {
                out->hasChipCap = true;
                out->chipCap = mwx7925GetLe64(data);
            }
            break;
        case MWX7925_NIC_CAP_EML_CAP:
            if (dataLen >= MWX7925_CAP_EML_MIN_SIZE) {
                out->hasEmlCap = true;
                out->emlCap = mwx7925GetLe16(data + 4);
            }
            break;
        default:
            break;
        }
        off += tlvLen;
    }
    return true;
}

#endif /* Mwx7925Cap_h */
