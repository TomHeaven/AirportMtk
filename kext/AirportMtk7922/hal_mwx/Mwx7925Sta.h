/*
 * Mwx7925Sta.h — P10 Connac3 (MT7925) STA / WTBL record TLV helpers.
 *
 * Cross-checked against Linux mt7925_mcu.h / mt7925_mcu.c
 * (mt7925_mcu_sta_cmd, mt7925_mcu_sta_phy_tlv, mt7925_mcu_sta_ht_tlv,
 * mt7925_mcu_sta_vht_tlv, mt7925_mcu_sta_rate_ctrl_tlv,
 * mt7925_mcu_sta_state_v2_tlv, mt7925_mcu_sta_hdr_trans_tlv,
 * mt7925_mcu_sta_ba, mt7925_mcu_sta_key_tlv), shared mt76_connac_mcu.h/.c
 * (sta_req_hdr, sta_rec_*, wtbl_*, mt76_connac_mcu_sta_basic_tlv,
 * mt76_connac_mcu_wtbl_generic_tlv, mt76_connac_mcu_add_nested_tlv) and
 * OpenBSD mt7925_mac_sta_update / mt7925_mcu_add_key_tlv / WTBL helpers.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Sta_h
#define Mwx7925Sta_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Rec.h"

/* ---- record sizes ------------------------------------------------------ */
#define MWX7925_STA_REQ_HDR_SIZE        8u
#define MWX7925_STA_BASIC_TLV_SIZE      20u
#define MWX7925_STA_PHY_TLV_SIZE        12u
#define MWX7925_STA_HT_TLV_SIZE         8u
#define MWX7925_STA_VHT_TLV_SIZE        16u
#define MWX7925_STA_RA_INFO_TLV_SIZE    16u
#define MWX7925_STA_STATE_V2_TLV_SIZE   16u
#define MWX7925_STA_HDR_TRANS_TLV_SIZE  8u
#define MWX7925_STA_BA_UNI_TLV_SIZE     16u
#define MWX7925_STA_SEC_UNI_TLV_SIZE    68u
#define MWX7925_STA_WTBL_OUTER_SIZE     12u
#define MWX7925_WTBL_GENERIC_TLV_SIZE   20u
#define MWX7925_WTBL_RX_TLV_SIZE        12u
#define MWX7925_WTBL_HT_TLV_SIZE        12u
#define MWX7925_WTBL_VHT_TLV_SIZE       12u
#define MWX7925_WTBL_HDR_TRANS_TLV_SIZE 8u
#define MWX7925_WTBL_SMPS_TLV_SIZE      8u
#define MWX7925_WTBL_BA_TLV_SIZE        28u

/* ---- STA_REC_* TLV tags (Linux mt76_connac_mcu.h / OpenBSD) ----------- */
#define MWX7925_STA_REC_BASIC           0x00u
#define MWX7925_STA_REC_RA              0x01u
#define MWX7925_STA_REC_BA              0x06u
#define MWX7925_STA_REC_STATE           0x07u
#define MWX7925_STA_REC_HT              0x09u
#define MWX7925_STA_REC_VHT             0x0au
#define MWX7925_STA_REC_KEY             0x0cu
#define MWX7925_STA_REC_WTBL            0x0du
#define MWX7925_STA_REC_HW_AMSDU        0x0fu
#define MWX7925_STA_REC_PHY             0x15u
#define MWX7925_STA_REC_KEY_V3          0x27u
#define MWX7925_STA_REC_HDR_TRANS       0x2bu
#define MWX7925_STA_REC_MLD             0x20u

/* ---- WTBL nested TLV tags / operations -------------------------------- */
#define MWX7925_WTBL_GENERIC            0x00u
#define MWX7925_WTBL_RX                 0x01u
#define MWX7925_WTBL_HT                 0x02u
#define MWX7925_WTBL_VHT                0x03u
#define MWX7925_WTBL_HDR_TRANS          0x06u
#define MWX7925_WTBL_BA                 0x08u
#define MWX7925_WTBL_SMPS               0x0du
#define MWX7925_WTBL_RESET_AND_SET      1u
#define MWX7925_WTBL_SET                2u
#define MWX7925_WTBL_QUERY              3u
#define MWX7925_WTBL_RESET_ALL          4u

/* ---- constants --------------------------------------------------------- */
#define MWX7925_STA_CONN_TYPE_INFRA_AP  0x00010002u /* STA_TYPE_AP|NETWORK_INFRA */
#define MWX7925_STA_CONN_TYPE_INFRA_BC  0x00010020u /* STA_TYPE_BC|NETWORK_INFRA */
#define MWX7925_STA_CONN_STATE_DISCONNECT  0u
#define MWX7925_STA_CONN_STATE_CONNECT     1u
#define MWX7925_STA_CONN_STATE_PORT_SECURE 2u
#define MWX7925_STA_EXTRA_INFO_VER      0x0001u
#define MWX7925_STA_EXTRA_INFO_NEW      0x0002u
#define MWX7925_RA_LEGACY_OFDM          0x3fc0u
#define MWX7925_RA_LEGACY_CCK           0x000fu
#define MWX7925_BA_TYPE_INVALID         0u
#define MWX7925_BA_TYPE_ORIGINATOR      1u
#define MWX7925_BA_TYPE_RECIPIENT       2u
#define MWX7925_RST_BA_MAC_TID_MATCH    0u
#define MWX7925_RST_BA_MAC_MATCH        1u
#define MWX7925_RST_BA_NO_MATCH         2u

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925StaReqHdr {
    uint8_t bssIdx;
    uint8_t wlanIdxLo;
    uint16_t tlvNum;
    uint8_t isTlvAppend;
    uint8_t muarIdx;
    uint8_t wlanIdxHi;
    uint8_t rsv;
} MWX7925_PACKED;

struct Mwx7925StaBasicTlv {
    uint16_t tag;
    uint16_t len;
    uint32_t connType;
    uint8_t connState;
    uint8_t qos;
    uint16_t aid;
    uint8_t peerAddr[6];
    uint16_t extraInfo;
} MWX7925_PACKED;

struct Mwx7925StaPhyTlv {
    uint16_t tag;
    uint16_t len;
    uint16_t basicRate;
    uint8_t phyType;
    uint8_t ampdu;
    uint8_t rtsPolicy;
    uint8_t rcpi;
    uint8_t maxAmpduLen;
    uint8_t rsv;
} MWX7925_PACKED;

struct Mwx7925StaHtTlv {
    uint16_t tag;
    uint16_t len;
    uint16_t htCap;
    uint16_t rsv;
} MWX7925_PACKED;

struct Mwx7925StaVhtTlv {
    uint16_t tag;
    uint16_t len;
    uint32_t vhtCap;
    uint16_t vhtRxMcsMap;
    uint16_t vhtTxMcsMap;
    uint8_t rtsBwSig;
    uint8_t rsv[3];
} MWX7925_PACKED;

struct Mwx7925StaRaInfoTlv {
    uint16_t tag;
    uint16_t len;
    uint16_t legacy;
    uint8_t rxMcsBitmask[10];
} MWX7925_PACKED;

struct Mwx7925StaStateV2Tlv {
    uint16_t tag;
    uint16_t len;
    uint8_t state;
    uint8_t rsv[3];
    uint32_t flags;
    uint8_t vhtOpmode;
    uint8_t action;
    uint8_t rsv2[2];
} MWX7925_PACKED;

struct Mwx7925StaHdrTransTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t fromDs;
    uint8_t toDs;
    uint8_t disRxHdrTran;
    uint8_t rsv;
} MWX7925_PACKED;

struct Mwx7925StaBaUniTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t tid;
    uint8_t baType;
    uint8_t amsdu;
    uint8_t baEn;
    uint16_t ssn;
    uint16_t winsize;
    uint8_t baRddRro;
    uint8_t rsv[3];
} MWX7925_PACKED;

struct Mwx7925StaSecUniTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t add;
    uint8_t txKey;
    uint8_t keyType;
    uint8_t isAuthenticator;
    uint8_t peerAddr[6];
    uint8_t bssIdx;
    uint8_t cipherId;
    uint8_t keyId;
    uint8_t keyLen;
    uint8_t wlanIdx;
    uint8_t mgmtProt;
    uint8_t key[32];
    uint8_t keyRsc[16];
} MWX7925_PACKED;

struct Mwx7925StaRecWtblTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t wlanIdxLo;
    uint8_t operation;
    uint16_t tlvNum;
    uint8_t wlanIdxHi;
    uint8_t rsv[3];
} MWX7925_PACKED;

struct Mwx7925WtblGenericTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t peerAddr[6];
    uint8_t muarIdx;
    uint8_t skipTx;
    uint8_t cfAck;
    uint8_t qos;
    uint8_t mesh;
    uint8_t adm;
    uint16_t partialAid;
    uint8_t bafEn;
    uint8_t aadOm;
} MWX7925_PACKED;

struct Mwx7925WtblRxTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t rcid;
    uint8_t rca1;
    uint8_t rca2;
    uint8_t rv;
    uint8_t rsv[4];
} MWX7925_PACKED;

struct Mwx7925WtblHtTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t ht;
    uint8_t ldpc;
    uint8_t af;
    uint8_t mm;
    uint8_t rsv[4];
} MWX7925_PACKED;

struct Mwx7925WtblVhtTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t ldpc;
    uint8_t dynBw;
    uint8_t vht;
    uint8_t txopPs;
    uint8_t rsv[4];
} MWX7925_PACKED;

struct Mwx7925WtblHdrTransTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t toDs;
    uint8_t fromDs;
    uint8_t noRxTrans;
    uint8_t rsv;
} MWX7925_PACKED;

struct Mwx7925WtblSmpsTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t smps;
    uint8_t rsv[3];
} MWX7925_PACKED;

struct Mwx7925WtblBaTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t tid;
    uint8_t baType;
    uint8_t rsv0[2];
    uint16_t sn;
    uint8_t baEn;
    uint8_t baWinsizeIdx;
    uint16_t baWinsize;
    uint8_t peerAddr[6];
    uint8_t rstBaTid;
    uint8_t rstBaSel;
    uint8_t rstBaSb;
    uint8_t bandIdx;
    uint8_t rsv1[4];
} MWX7925_PACKED;

/* ---- generic TLV buffer appender -------------------------------------- */
/*
 * TLV convention: tag and len are little-endian; len is the total TLV size
 * including the 4-byte header (matches Linux mt76_connac_mcu_add_tlv() and
 * OpenBSD mwx_append_tlv()).  No alignment padding is applied for MT7925.
 */
struct Mwx7925TlvBuf {
    uint8_t *buf;
    uint32_t cap;
    uint32_t used;
    uint16_t count;
    bool overflow;
};

static inline void
mwx7925TlvBufInit(struct Mwx7925TlvBuf *b, uint8_t *buf, uint32_t cap)
{
    b->buf = buf;
    b->cap = cap;
    b->used = 0;
    b->count = 0;
    b->overflow = false;
}

static inline uint8_t *
mwx7925TlvBufAdd(struct Mwx7925TlvBuf *b, uint16_t tag, uint16_t tlvLen)
{
    uint8_t *p;
    if (b == 0 || b->overflow || tlvLen < MWX7925_TLV_HDR_BYTES ||
        (uint32_t)tlvLen > b->cap - b->used) {
        if (b != 0)
            b->overflow = true;
        return 0;
    }
    p = b->buf + b->used;
    mwx7925McuZero(p, tlvLen);
    mwx7925TlvWriteHdr(p, tag, tlvLen);
    b->used += tlvLen;
    b->count++;
    return p;
}

/* ---- STA request header / record TLV builders ------------------------- */
static inline void
mwx7925StaFillReqHdr(uint8_t *dst, uint8_t bssIdx, uint8_t muarIdx,
                     uint16_t wlanIdx, uint16_t tlvNum)
{
    mwx7925McuZero(dst, MWX7925_STA_REQ_HDR_SIZE);
    dst[0] = bssIdx;
    dst[1] = (uint8_t)(wlanIdx & 0xffu);
    mwx7925PutLe16(dst + 2, tlvNum);
    dst[4] = 1; /* is_tlv_append */
    dst[5] = muarIdx;
    dst[6] = (uint8_t)((wlanIdx >> 8) & 0xffu);
}

/*
 * Convert net80211 ni_rates.rs_rates[] (0.5 Mbps units, 0x80 = basic) into
 * the MT7925 STA_REC_PHY basic_rate and STA_REC_RA legacy bitmaps used by
 * itlmt7925 m3Sta(): OFDM bits 0..7 = {6,9,12,18,24,36,48,54} Mbps, CCK bits
 * 0..3 = {1,2,5.5,11} Mbps.  ra_legacy = (OFDM supported << 6) | CCK (2.4G);
 * basic_rate = CCK basic | (OFDM basic << 4) on 2.4G, else OFDM basic.
 */
static inline void
mwx7925StaApRates(const uint8_t *rates, uint32_t nrates, bool is2g,
                  uint16_t *basicRateOut, uint16_t *raLegacyOut)
{
    static const uint8_t k5[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };
    static const uint8_t k2[4] = { 2, 4, 11, 22 };
    uint8_t supp = 0, basic = 0, cck = 0, basicCck = 0;
    uint32_t i, k;

    if (rates == 0 || nrates == 0) {
        /* Unknown rateset: conservative full OFDM + CCK defaults. */
        supp = 0xff;
        basic = 0x15;
        cck = 0x0f;
        basicCck = 0x0f;
    } else {
        for (i = 0; i < nrates; i++) {
            uint8_t r = (uint8_t)(rates[i] & 0x7fu);
            bool b = (rates[i] & 0x80u) != 0;
            for (k = 0; k < 8u; k++) {
                if (r == k5[k]) {
                    supp |= (uint8_t)(1u << k);
                    if (b)
                        basic |= (uint8_t)(1u << k);
                }
            }
            for (k = 0; k < 4u; k++) {
                if (r == k2[k]) {
                    cck |= (uint8_t)(1u << k);
                    if (b)
                        basicCck |= (uint8_t)(1u << k);
                }
            }
        }
    }
    if (basicRateOut != 0) {
        *basicRateOut = is2g ?
            (uint16_t)((uint16_t)basicCck | ((uint16_t)basic << 4)) :
            (uint16_t)basic;
    }
    if (raLegacyOut != 0) {
        *raLegacyOut = (uint16_t)(((uint16_t)supp << 6) |
                                  (is2g ? (uint16_t)cck : 0u));
    }
}

struct Mwx7925StaBasicArgs {
    uint32_t connType;
    uint8_t connState;
    uint8_t qos;
    uint16_t aid;
    uint8_t peerAddr[6];
    uint16_t extraInfo;
};

static inline uint8_t *
mwx7925StaAddBasic(struct Mwx7925TlvBuf *b,
                   const struct Mwx7925StaBasicArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_BASIC,
                                  MWX7925_STA_BASIC_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925PutLe32(p + 4, a->connType);
    p[8] = a->connState;
    p[9] = a->qos;
    mwx7925PutLe16(p + 10, a->aid);
    mwx7925McuCopy(p + 12, a->peerAddr, 6);
    mwx7925PutLe16(p + 18, a->extraInfo);
    return p;
}

struct Mwx7925StaPhyArgs {
    uint16_t basicRate;
    uint8_t phyType;
    uint8_t ampdu;
    uint8_t rtsPolicy;
    uint8_t rcpi;
    uint8_t maxAmpduLen;
};

static inline uint8_t *
mwx7925StaAddPhy(struct Mwx7925TlvBuf *b,
                 const struct Mwx7925StaPhyArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_PHY,
                                  MWX7925_STA_PHY_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925PutLe16(p + 4, a->basicRate);
    p[6] = a->phyType;
    p[7] = a->ampdu;
    p[8] = a->rtsPolicy;
    p[9] = a->rcpi;
    p[10] = a->maxAmpduLen;
    return p;
}

static inline uint8_t *
mwx7925StaAddHt(struct Mwx7925TlvBuf *b, uint16_t htCap)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_HT,
                                  MWX7925_STA_HT_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925PutLe16(p + 4, htCap);
    return p;
}

struct Mwx7925StaVhtArgs {
    uint32_t vhtCap;
    uint16_t rxMcsMap;
    uint16_t txMcsMap;
    uint8_t rtsBwSig;
};

static inline uint8_t *
mwx7925StaAddVht(struct Mwx7925TlvBuf *b,
                 const struct Mwx7925StaVhtArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_VHT,
                                  MWX7925_STA_VHT_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925PutLe32(p + 4, a->vhtCap);
    mwx7925PutLe16(p + 8, a->rxMcsMap);
    mwx7925PutLe16(p + 10, a->txMcsMap);
    p[12] = a->rtsBwSig;
    return p;
}

static inline uint8_t *
mwx7925StaAddRaInfo(struct Mwx7925TlvBuf *b, uint16_t legacy,
                    const uint8_t *rxMcsBitmask)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_RA,
                                  MWX7925_STA_RA_INFO_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925PutLe16(p + 4, legacy);
    if (rxMcsBitmask != 0)
        mwx7925McuCopy(p + 6, rxMcsBitmask, 10);
    return p;
}

struct Mwx7925StaStateArgs {
    uint8_t state;
    uint32_t flags;
    uint8_t vhtOpmode;
    uint8_t action;
};

/*
 * P10-4s: MT7925 STA_REC_STATE v2 vht_opmode (Linux mt7925_mcu_sta_state_v2_tlv,
 * itlmt7925 m3Sta, WTLWireless staRec): bandwidth | rx_nss << 4, where rx_nss
 * is the stream count (1..8), unlike Connac2 which stores rx_nss - 1.
 * mwx7925StaVhtNss picks the highest non-"not supported" field of an AP VHT
 * rx_mcs_map (2 bits per stream) and caps it to the local NIC stream count.
 */
static inline uint8_t
mwx7925StaVhtNss(uint16_t vhtMap, uint8_t maxNss)
{
    uint8_t n = 0;
    uint32_t i;
    for (i = 0; i < 8u; i++) {
        if (((vhtMap >> (2u * i)) & 3u) != 3u)
            n = (uint8_t)(i + 1u);
    }
    if (n == 0)
        n = 1;
    if (maxNss >= 1u && n > maxNss)
        n = maxNss;
    if (n > 8u)
        n = 8u;
    return n;
}

static inline uint8_t
mwx7925StaVhtOpmode(uint8_t bwCode, uint8_t rxNss)
{
    return (uint8_t)((bwCode & 3u) | ((rxNss & 7u) << 4));
}

static inline uint8_t *
mwx7925StaAddStateV2(struct Mwx7925TlvBuf *b,
                     const struct Mwx7925StaStateArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_STATE,
                                  MWX7925_STA_STATE_V2_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = a->state;
    mwx7925PutLe32(p + 8, a->flags);
    p[12] = a->vhtOpmode;
    p[13] = a->action;
    return p;
}

struct Mwx7925StaHdrTransArgs {
    uint8_t fromDs;
    uint8_t toDs;
    uint8_t disRxHdrTran;
};

static inline uint8_t *
mwx7925StaAddHdrTrans(struct Mwx7925TlvBuf *b,
                      const struct Mwx7925StaHdrTransArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_HDR_TRANS,
                                  MWX7925_STA_HDR_TRANS_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = a->fromDs;
    p[5] = a->toDs;
    p[6] = a->disRxHdrTran;
    return p;
}

struct Mwx7925StaBaArgs {
    uint8_t tid;
    uint8_t baType;
    uint8_t amsdu;
    uint8_t baEn;
    uint16_t ssn;
    uint16_t winsize;
    uint8_t baRddRro;
};

static inline uint8_t *
mwx7925StaAddBaUni(struct Mwx7925TlvBuf *b,
                   const struct Mwx7925StaBaArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_BA,
                                  MWX7925_STA_BA_UNI_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = a->tid;
    p[5] = a->baType;
    p[6] = a->amsdu;
    p[7] = a->baEn;
    mwx7925PutLe16(p + 8, a->ssn);
    mwx7925PutLe16(p + 10, a->winsize);
    p[12] = a->baRddRro;
    return p;
}

struct Mwx7925StaKeyArgs {
    uint8_t add;
    uint8_t txKey;
    uint8_t keyType;
    uint8_t isAuthenticator;
    uint8_t peerAddr[6];
    uint8_t bssIdx;
    uint8_t cipherId;
    uint8_t keyId;
    uint8_t keyLen;
    uint8_t wlanIdx;
    uint8_t mgmtProt;
    uint8_t key[32];
    uint8_t keyRsc[16];
};

static inline uint8_t *
mwx7925StaAddKeyV3(struct Mwx7925TlvBuf *b,
                   const struct Mwx7925StaKeyArgs *a)
{
    uint8_t *p = mwx7925TlvBufAdd(b, MWX7925_STA_REC_KEY_V3,
                                  MWX7925_STA_SEC_UNI_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = a->add;
    p[5] = a->txKey;
    p[6] = a->keyType;
    p[7] = a->isAuthenticator;
    mwx7925McuCopy(p + 8, a->peerAddr, 6);
    p[14] = a->bssIdx;
    p[15] = a->cipherId;
    p[16] = a->keyId;
    p[17] = a->keyLen;
    p[18] = a->wlanIdx;
    p[19] = a->mgmtProt;
    mwx7925McuCopy(p + 20, a->key, 32);
    mwx7925McuCopy(p + 52, a->keyRsc, 16);
    return p;
}

/* ---- WTBL nested TLV builders ----------------------------------------- */
struct Mwx7925WtblBuilder {
    struct Mwx7925TlvBuf *buf;
    uint8_t *outer;
};

/*
 * Start a STA_REC_WTBL outer TLV (tag 0x0d): 12-byte header (tag/len +
 * wtbl_req_hdr), followed by nested WTBL_* TLVs.  Each nested TLV adds its
 * total length to outer->len and increments outer->tlv_num (Linux
 * mt76_connac_mcu_add_nested_tlv / OpenBSD mt76_connac_mcu_wtbl_*).
 */
static inline bool
mwx7925WtblBegin(struct Mwx7925WtblBuilder *w, struct Mwx7925TlvBuf *buf,
                 uint16_t wlanIdx, uint8_t operation)
{
    uint8_t *p;
    if (w == 0 || buf == 0)
        return false;
    p = mwx7925TlvBufAdd(buf, MWX7925_STA_REC_WTBL,
                         MWX7925_STA_WTBL_OUTER_SIZE);
    w->buf = buf;
    w->outer = p;
    if (p == 0)
        return false;
    p[4] = (uint8_t)(wlanIdx & 0xffu);
    p[5] = operation;
    mwx7925PutLe16(p + 6, 0);
    p[8] = (uint8_t)((wlanIdx >> 8) & 0xffu);
    return true;
}

static inline uint8_t *
mwx7925WtblAddNested(struct Mwx7925WtblBuilder *w, uint16_t tag,
                     uint16_t tlvLen)
{
    uint8_t *p;
    if (w == 0 || w->outer == 0)
        return 0;
    p = mwx7925TlvBufAdd(w->buf, tag, tlvLen);
    if (p == 0)
        return 0;
    /* Nested TLVs are counted in outer->tlv_num, not the parent list. */
    if (w->buf->count > 0)
        w->buf->count--;
    mwx7925PutLe16(w->outer + 2,
                   (uint16_t)(mwx7925GetLe16(w->outer + 2) + tlvLen));
    mwx7925PutLe16(w->outer + 6,
                   (uint16_t)(mwx7925GetLe16(w->outer + 6) + 1));
    return p;
}

struct Mwx7925WtblGenericArgs {
    uint8_t peerAddr[6];
    uint8_t muarIdx;
    uint8_t skipTx;
    uint8_t cfAck;
    uint8_t qos;
    uint8_t mesh;
    uint8_t adm;
    uint16_t partialAid;
    uint8_t bafEn;
    uint8_t aadOm;
};

static inline uint8_t *
mwx7925WtblAddGeneric(struct Mwx7925WtblBuilder *w,
                      const struct Mwx7925WtblGenericArgs *a)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_GENERIC,
                                      MWX7925_WTBL_GENERIC_TLV_SIZE);
    if (p == 0)
        return 0;
    mwx7925McuCopy(p + 4, a->peerAddr, 6);
    p[10] = a->muarIdx;
    p[11] = a->skipTx;
    p[12] = a->cfAck;
    p[13] = a->qos;
    p[14] = a->mesh;
    p[15] = a->adm;
    mwx7925PutLe16(p + 16, a->partialAid);
    p[18] = a->bafEn;
    p[19] = a->aadOm;
    return p;
}

static inline uint8_t *
mwx7925WtblAddRx(struct Mwx7925WtblBuilder *w, uint8_t rcid, uint8_t rca1,
                 uint8_t rca2, uint8_t rv)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_RX,
                                      MWX7925_WTBL_RX_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = rcid;
    p[5] = rca1;
    p[6] = rca2;
    p[7] = rv;
    return p;
}

static inline uint8_t *
mwx7925WtblAddHdrTrans(struct Mwx7925WtblBuilder *w, uint8_t toDs,
                       uint8_t fromDs, uint8_t noRxTrans)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_HDR_TRANS,
                                      MWX7925_WTBL_HDR_TRANS_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = toDs;
    p[5] = fromDs;
    p[6] = noRxTrans;
    return p;
}

static inline uint8_t *
mwx7925WtblAddHt(struct Mwx7925WtblBuilder *w, uint8_t ht, uint8_t ldpc,
                 uint8_t af, uint8_t mm)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_HT,
                                      MWX7925_WTBL_HT_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = ht;
    p[5] = ldpc;
    p[6] = af;
    p[7] = mm;
    return p;
}

static inline uint8_t *
mwx7925WtblAddVht(struct Mwx7925WtblBuilder *w, uint8_t ldpc, uint8_t dynBw,
                  uint8_t vht, uint8_t txopPs)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_VHT,
                                      MWX7925_WTBL_VHT_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = ldpc;
    p[5] = dynBw;
    p[6] = vht;
    p[7] = txopPs;
    return p;
}

static inline uint8_t *
mwx7925WtblAddSmps(struct Mwx7925WtblBuilder *w, uint8_t smps)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_SMPS,
                                      MWX7925_WTBL_SMPS_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = smps;
    return p;
}

struct Mwx7925WtblBaArgs {
    uint8_t tid;
    uint8_t baType;
    uint16_t sn;
    uint8_t baEn;
    uint8_t baWinsizeIdx;
    uint16_t baWinsize;
    uint8_t peerAddr[6];
    uint8_t rstBaTid;
    uint8_t rstBaSel;
    uint8_t rstBaSb;
    uint8_t bandIdx;
};

static inline uint8_t *
mwx7925WtblAddBa(struct Mwx7925WtblBuilder *w,
                 const struct Mwx7925WtblBaArgs *a)
{
    uint8_t *p = mwx7925WtblAddNested(w, MWX7925_WTBL_BA,
                                      MWX7925_WTBL_BA_TLV_SIZE);
    if (p == 0)
        return 0;
    p[4] = a->tid;
    p[5] = a->baType;
    mwx7925PutLe16(p + 8, a->sn);
    p[10] = a->baEn;
    p[11] = a->baWinsizeIdx;
    mwx7925PutLe16(p + 12, a->baWinsize);
    mwx7925McuCopy(p + 14, a->peerAddr, 6);
    p[20] = a->rstBaTid;
    p[21] = a->rstBaSel;
    p[22] = a->rstBaSb;
    p[23] = a->bandIdx;
    return p;
}

#endif /* Mwx7925Sta_h */
