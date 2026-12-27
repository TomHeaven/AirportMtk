/*
 * Mwx7925Rec.h — P10 Connac3 (MT7925) BSS record TLV helpers.
 *
 * Cross-checked against Linux mt7925_mcu.h / mt7925_mcu.c
 * (__mt7925_mcu_alloc_bss_req, mt7925_mcu_bss_basic_tlv,
 * mt7925_mcu_bss_sec_tlv, mt7925_mcu_bss_bmc_tlv, mt7925_mcu_bss_qos_tlv,
 * mt7925_mcu_bss_mld_tlv, mt7925_mcu_bss_ifs_tlv, mt7925_mcu_bss_rlm_tlv,
 * mt7925_mcu_add_bss_info_sta) and OpenBSD mt7925_mcu_add_bss_info.
 *
 * Note: OpenBSD's inline RLM struct has an extra `short_st` byte at
 * offset 10 (shifting ht_op_info/sco/band); Linux bss_rlm_tlv puts
 * ht_op_info at offset 10, sco at 11, band at 12, pad[3] at 13..15.
 * This header follows Linux.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Rec_h
#define Mwx7925Rec_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

#define MWX7925_BSS_REQ_HDR_SIZE        4u
#define MWX7925_BSS_BASIC_TLV_SIZE      32u
#define MWX7925_BSS_SEC_TLV_SIZE        8u
#define MWX7925_BSS_RATE_TLV_SIZE       16u
#define MWX7925_BSS_QOS_TLV_SIZE        8u
#define MWX7925_BSS_IFS_TLV_SIZE        20u
#define MWX7925_BSS_RLM_TLV_SIZE        16u
#define MWX7925_BSS_MLD_TLV_SIZE        20u
#define MWX7925_BSS_REQ_BASE_BYTES      88u /* hdr+basic+sec+rate+qos+ifs */

/* UNI_BSS_INFO_* TLV tags (Linux mt76_connac_mcu.h / OpenBSD) */
#define MWX7925_UNI_BSS_INFO_BASIC      0u
#define MWX7925_UNI_BSS_INFO_RLM        2u
#define MWX7925_UNI_BSS_INFO_RATE       11u
#define MWX7925_UNI_BSS_INFO_QBSS       15u
#define MWX7925_UNI_BSS_INFO_SEC        16u
#define MWX7925_UNI_BSS_INFO_IFS_TIME   23u
#define MWX7925_UNI_BSS_INFO_MLD        26u

/* connection type / basic phy / rate constants */
#define MWX7925_BSS_CONN_TYPE_STA       0x00010001u /* STA_TYPE_STA|NETWORK_INFRA */
#define MWX7925_BSS_NONHT_BASIC_ERP     1u          /* PHY_TYPE_ERP_INDEX */
#define MWX7925_BSS_NONHT_BASIC_OFDM    3u          /* PHY_TYPE_OFDM_INDEX */
#define MWX7925_BSS_HR_DSSS_BASIC_RATE  0x000fu     /* GENMASK(3,0) */
#define MWX7925_BSS_OFDM_BASIC_RATE     0x0540u     /* BIT(6)|BIT(8)|BIT(10) */
#define MWX7925_BSS_HW_BSSID_0          0u
#define MWX7925_BSS_EXT_BSSID_START     0x10u

/* channel bandwidth (CMD_CBW_*) */
#define MWX7925_BSS_BW_20MHZ            0u
#define MWX7925_BSS_BW_40MHZ            1u
#define MWX7925_BSS_BW_80MHZ            2u
#define MWX7925_BSS_BW_160MHZ           3u
#define MWX7925_BSS_BW_10MHZ            4u
#define MWX7925_BSS_BW_5MHZ             5u
#define MWX7925_BSS_BW_8080MHZ          6u

/* BSS security modes (Linux mt7925_mt7925.h) */
#define MWX7925_BSS_MODE_OPEN           0u
#define MWX7925_BSS_MODE_SHARED         1u
#define MWX7925_BSS_MODE_WPA2_PSK       7u
#define MWX7925_BSS_MODE_WPA3_SAE       11u

/* Connac3 cipher IDs (enum connac3_mcu_cipher_type) */
#define MWX7925_CIPHER_NONE             0u
#define MWX7925_CIPHER_WEP40            1u
#define MWX7925_CIPHER_TKIP             2u
#define MWX7925_CIPHER_AES_CCMP         4u
#define MWX7925_CIPHER_WEP104           5u
#define MWX7925_CIPHER_BIP_CMAC_128     6u
#define MWX7925_CIPHER_WEP128           7u
#define MWX7925_CIPHER_WAPI             8u
#define MWX7925_CIPHER_CCMP_256         10u
#define MWX7925_CIPHER_GCMP             11u
#define MWX7925_CIPHER_GCMP_256         12u

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925BssReqHdr {
    uint8_t bssIdx;
    uint8_t rsv[3];
} MWX7925_PACKED;

struct Mwx7925BssBasicTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t active;
    uint8_t omacIdx;
    uint8_t hwBssIdx;
    uint8_t bandIdx;
    uint32_t connType;
    uint8_t connState;
    uint8_t wmmIdx;
    uint8_t bssid[6];
    uint16_t bmcTxWlanIdx;
    uint16_t bcnInterval;
    uint8_t dtimPeriod;
    uint8_t phymode;
    uint16_t staIdx;
    uint16_t nonhtBasicPhy;
    uint8_t phymodeExt;
    uint8_t linkIdx;
} MWX7925_PACKED;

struct Mwx7925BssSecTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t mode;
    uint8_t status;
    uint8_t cipher;
    uint8_t rsv;
} MWX7925_PACKED;

struct Mwx7925BssRateTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t rsv1[2];
    uint16_t basicRate;
    uint16_t bcTrans;
    uint16_t mcTrans;
    uint8_t shortPreamble;
    uint8_t bcFixedRate;
    uint8_t mcFixedRate;
    uint8_t rsv2;
} MWX7925_PACKED;

struct Mwx7925BssQosTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t qos;
    uint8_t pad[3];
} MWX7925_PACKED;

struct Mwx7925BssIfsTimeTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t slotValid;
    uint8_t sifsValid;
    uint8_t rifsValid;
    uint8_t eifsValid;
    uint16_t slotTime;
    uint16_t sifsTime;
    uint16_t rifsTime;
    uint16_t eifsTime;
    uint8_t eifsCckValid;
    uint8_t rsv;
    uint16_t eifsCckTime;
} MWX7925_PACKED;

struct Mwx7925BssRlmTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t controlChannel;
    uint8_t centerChan;
    uint8_t centerChan2;
    uint8_t bw;
    uint8_t txStreams;
    uint8_t rxStreams;
    uint8_t htOpInfo;
    uint8_t sco;
    uint8_t band;
    uint8_t pad[3];
} MWX7925_PACKED;

struct Mwx7925BssMldTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t groupMldId;
    uint8_t ownMldId;
    uint8_t macAddr[6];
    uint8_t remapIdx;
    uint8_t linkId;
    uint8_t emlEnable;
    uint8_t maxLinkNum;
    uint8_t hybridMode;
    uint8_t rsv[3];
} MWX7925_PACKED;

/* ---- pure helpers ------------------------------------------------------ */
/* Linux mt7925_mcu_bss_sec_tlv() mode/status derivation. */
static inline void
mwx7925BssSecMode(uint8_t cipher, uint8_t *mode, uint8_t *status)
{
    uint8_t m, st;
    switch (cipher) {
    case MWX7925_CIPHER_GCMP_256:
    case MWX7925_CIPHER_GCMP:
        m = MWX7925_BSS_MODE_WPA3_SAE;
        st = 8;
        break;
    case MWX7925_CIPHER_AES_CCMP:
        m = MWX7925_BSS_MODE_WPA2_PSK;
        st = 6;
        break;
    case MWX7925_CIPHER_TKIP:
        m = MWX7925_BSS_MODE_WPA2_PSK;
        st = 4;
        break;
    case MWX7925_CIPHER_WEP104:
    case MWX7925_CIPHER_WEP40:
        m = MWX7925_BSS_MODE_SHARED;
        st = 0;
        break;
    default:
        m = MWX7925_BSS_MODE_OPEN;
        st = 1;
        break;
    }
    if (mode != 0)
        *mode = m;
    if (status != 0)
        *status = st;
}

/* Linux mt7925_mcu_bss_bmc_tlv() basic rate / short preamble by band. */
static inline void
mwx7925BssRateDefaults(uint8_t band, uint16_t *basicRate,
                       uint8_t *shortPreamble)
{
    if (band == 1) {
        if (basicRate != 0)
            *basicRate = MWX7925_BSS_HR_DSSS_BASIC_RATE;
        if (shortPreamble != 0)
            *shortPreamble = 1;
    } else {
        if (basicRate != 0)
            *basicRate = MWX7925_BSS_OFDM_BASIC_RATE;
        if (shortPreamble != 0)
            *shortPreamble = 0;
    }
}

/* Linux mt7925_mcu_bss_rlm_tlv() SCA/SCB sector (1 = SCA, 3 = SCB). */
static inline uint8_t
mwx7925BssRlmSco(uint8_t controlChannel, uint8_t centerChan)
{
    if (controlChannel < centerChan)
        return 1;
    if (controlChannel > centerChan)
        return 3;
    return 0;
}

struct Mwx7925BssReqArgs {
    /* bss_req_hdr / basic TLV */
    uint8_t bssIdx;
    uint8_t active;
    uint8_t omacIdx;
    uint8_t bandIdx;
    uint32_t connType;
    uint8_t connState;
    uint8_t wmmIdx;
    uint8_t bssid[6];
    uint16_t bmcTxWlanIdx;
    uint16_t bcnInterval;
    uint8_t dtimPeriod;
    uint8_t phymode;
    uint16_t staIdx;
    uint8_t phymodeExt;
    uint8_t linkIdx;
    /* sec / rate / qos */
    uint8_t cipher;
    uint8_t band;       /* 1: 2.4G, 2: 5G, 3: 6G */
    uint16_t bcTrans;
    uint16_t mcTrans;
    uint8_t bcFixedRate;
    uint8_t mcFixedRate;
    uint8_t qos;
    /* IFS timing */
    uint8_t slotValid;
    uint8_t sifsValid;
    uint8_t rifsValid;
    uint8_t eifsValid;
    uint16_t slotTime;
    uint16_t sifsTime;
    uint16_t rifsTime;
    uint16_t eifsTime;
    uint8_t eifsCckValid;
    uint16_t eifsCckTime;
    /* optional MLD TLV */
    bool includeMld;
    uint8_t mldGroupMldId;
    uint8_t mldOwnMldId;
    uint8_t mldMac[6];
    uint8_t mldRemapIdx;
    uint8_t mldLinkId;
    uint8_t mldEmlEnable;
    uint8_t mldMaxLinkNum;
    uint8_t mldHybridMode;
    /* optional RLM TLV */
    bool includeRlm;
    uint8_t controlChannel;
    uint8_t centerChan;
    uint8_t centerChan2;
    uint8_t bw;
    uint8_t txStreams;
    uint8_t rxStreams;
    uint8_t htOpInfo;
};

static inline int32_t
mwx7925BssReqSize(const struct Mwx7925BssReqArgs *a)
{
    uint32_t size = MWX7925_BSS_REQ_BASE_BYTES;
    if (a == 0)
        return -1;
    if (a->includeMld)
        size += MWX7925_BSS_MLD_TLV_SIZE;
    if (a->includeRlm)
        size += MWX7925_BSS_RLM_TLV_SIZE;
    return (int32_t)size;
}

/*
 * Build the BSS_INFO_UPDATE payload: bss_req_hdr + BASIC + SEC + RATE +
 * QBSS + [MLD] + IFS + [RLM], following Linux mt7925_mcu_add_bss_info_sta.
 * Returns payload bytes or -1.
 */
static inline int32_t
mwx7925BssBuildReq(uint8_t *dst, uint32_t cap,
                   const struct Mwx7925BssReqArgs *a)
{
    int32_t sz = mwx7925BssReqSize(a);
    uint32_t off = 0;
    uint8_t secMode = 0, secStatus = 0, shortPreamble = 0;
    uint16_t basicRate = 0;

    if (dst == 0 || sz < 0 || (uint32_t)sz > cap)
        return -1;
    mwx7925McuZero(dst, (uint32_t)sz);

    /* bss_req_hdr */
    dst[0] = a->bssIdx;
    off = MWX7925_BSS_REQ_HDR_SIZE;

    /* UNI_BSS_INFO_BASIC */
    mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_BASIC,
                       (uint16_t)MWX7925_BSS_BASIC_TLV_SIZE);
    dst[off + 4] = a->active;
    dst[off + 5] = a->omacIdx;
    dst[off + 6] = (a->omacIdx > MWX7925_BSS_EXT_BSSID_START) ?
        MWX7925_BSS_HW_BSSID_0 : a->omacIdx;
    dst[off + 7] = a->bandIdx;
    mwx7925PutLe32(dst + off + 8, a->connType);
    dst[off + 12] = a->connState;
    dst[off + 13] = a->wmmIdx;
    mwx7925McuCopy(dst + off + 14, a->bssid, 6);
    mwx7925PutLe16(dst + off + 20, a->bmcTxWlanIdx);
    mwx7925PutLe16(dst + off + 22, a->bcnInterval);
    dst[off + 24] = a->dtimPeriod;
    dst[off + 25] = a->phymode;
    mwx7925PutLe16(dst + off + 26, a->staIdx);
    mwx7925PutLe16(dst + off + 28,
                   (a->band == 1) ? MWX7925_BSS_NONHT_BASIC_ERP :
                                    MWX7925_BSS_NONHT_BASIC_OFDM);
    dst[off + 30] = a->phymodeExt;
    dst[off + 31] = a->linkIdx;
    off += MWX7925_BSS_BASIC_TLV_SIZE;

    /* UNI_BSS_INFO_SEC */
    mwx7925BssSecMode(a->cipher, &secMode, &secStatus);
    mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_SEC,
                       (uint16_t)MWX7925_BSS_SEC_TLV_SIZE);
    dst[off + 4] = secMode;
    dst[off + 5] = secStatus;
    dst[off + 6] = a->cipher;
    off += MWX7925_BSS_SEC_TLV_SIZE;

    /* UNI_BSS_INFO_RATE */
    mwx7925BssRateDefaults(a->band, &basicRate, &shortPreamble);
    mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_RATE,
                       (uint16_t)MWX7925_BSS_RATE_TLV_SIZE);
    mwx7925PutLe16(dst + off + 6, basicRate);
    mwx7925PutLe16(dst + off + 8, a->bcTrans);
    mwx7925PutLe16(dst + off + 10, a->mcTrans);
    dst[off + 12] = shortPreamble;
    dst[off + 13] = a->bcFixedRate;
    dst[off + 14] = a->mcFixedRate;
    off += MWX7925_BSS_RATE_TLV_SIZE;

    /* UNI_BSS_INFO_QBSS */
    mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_QBSS,
                       (uint16_t)MWX7925_BSS_QOS_TLV_SIZE);
    dst[off + 4] = a->qos;
    off += MWX7925_BSS_QOS_TLV_SIZE;

    /* optional UNI_BSS_INFO_MLD */
    if (a->includeMld) {
        mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_MLD,
                           (uint16_t)MWX7925_BSS_MLD_TLV_SIZE);
        dst[off + 4] = a->mldGroupMldId;
        dst[off + 5] = a->mldOwnMldId;
        mwx7925McuCopy(dst + off + 6, a->mldMac, 6);
        dst[off + 12] = a->mldRemapIdx;
        dst[off + 13] = a->mldLinkId;
        dst[off + 14] = a->mldEmlEnable;
        dst[off + 15] = a->mldMaxLinkNum;
        dst[off + 16] = a->mldHybridMode;
        off += MWX7925_BSS_MLD_TLV_SIZE;
    }

    /* UNI_BSS_INFO_IFS_TIME */
    mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_IFS_TIME,
                       (uint16_t)MWX7925_BSS_IFS_TLV_SIZE);
    dst[off + 4] = a->slotValid;
    dst[off + 5] = a->sifsValid;
    dst[off + 6] = a->rifsValid;
    dst[off + 7] = a->eifsValid;
    mwx7925PutLe16(dst + off + 8, a->slotTime);
    mwx7925PutLe16(dst + off + 10, a->sifsTime);
    mwx7925PutLe16(dst + off + 12, a->rifsTime);
    mwx7925PutLe16(dst + off + 14, a->eifsTime);
    dst[off + 16] = a->eifsCckValid;
    mwx7925PutLe16(dst + off + 18, a->eifsCckTime);
    off += MWX7925_BSS_IFS_TLV_SIZE;

    /* optional UNI_BSS_INFO_RLM */
    if (a->includeRlm) {
        mwx7925TlvWriteHdr(dst + off, MWX7925_UNI_BSS_INFO_RLM,
                           (uint16_t)MWX7925_BSS_RLM_TLV_SIZE);
        dst[off + 4] = a->controlChannel;
        dst[off + 5] = a->centerChan;
        dst[off + 6] = a->centerChan2;
        dst[off + 7] = a->bw;
        dst[off + 8] = a->txStreams;
        dst[off + 9] = a->rxStreams;
        dst[off + 10] = a->htOpInfo;
        dst[off + 11] = mwx7925BssRlmSco(a->controlChannel, a->centerChan);
        dst[off + 12] = a->band;
        off += MWX7925_BSS_RLM_TLV_SIZE;
    }
    return (int32_t)off;
}

/* Build 48-byte UNI TXD + BSS payload; returns total bytes or -1. */
static inline int32_t
mwx7925BssBuildMsg(uint8_t *dst, uint32_t cap,
                   const struct Mwx7925BssReqArgs *a, uint8_t seq)
{
    int32_t payload = mwx7925BssReqSize(a);
    uint32_t total;
    if (dst == 0 || payload < 0)
        return -1;
    total = MWX7925_MCU_UNI_TXD_SIZE + (uint32_t)payload;
    if (total > cap || total > 0xffffu)
        return -1;
    mwx7925McuFillUniTxd(dst, MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE,
                         (uint16_t)payload, seq);
    if (mwx7925BssBuildReq(dst + MWX7925_MCU_UNI_TXD_SIZE,
                           cap - MWX7925_MCU_UNI_TXD_SIZE, a) != payload)
        return -1;
    return (int32_t)total;
}

#endif /* Mwx7925Rec_h */
