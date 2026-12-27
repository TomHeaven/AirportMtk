/*
 * Mwx7925Rxd.h — P10 Connac3 (MT7925) RX descriptor (RXD) field helpers.
 *
 * Ported from OpenBSD sys/dev/pci/if_mwxreg.h (MT7925_RXD1/2/3_*) and the
 * mt7925_mac_fill_rx() header-gap logic in if_mwx.c.  Header-only and
 * kernel-independent for host unit tests.  The full Connac3 TXD header is
 * deferred until Linux mt7925/mac.h (mt76_connac3_mac.h) is available to
 * cross-check the OpenBSD TXD1 mask constants (some overlap there).
 */
#ifndef Mwx7925Rxd_h
#define Mwx7925Rxd_h

#include <stdint.h>
#include <stdbool.h>
#include "Mwx7925Mcu.h"

#define MWX7925_RXD1_WLAN_IDX_MASK      0x00000fffu
#define MWX7925_RXD1_GROUP_1            (1u << 16)
#define MWX7925_RXD1_GROUP_2            (1u << 17)
#define MWX7925_RXD1_GROUP_3            (1u << 18)
#define MWX7925_RXD1_GROUP_4            (1u << 19)
#define MWX7925_RXD1_GROUP_5            (1u << 20)
#define MWX7925_RXD1_KEY_ID_MASK        0x00600000u
#define MWX7925_RXD1_KEY_ID_SHIFT       21
#define MWX7925_RXD1_BAND_IDX_MASK      0x18000000u
#define MWX7925_RXD1_BAND_IDX_SHIFT     27

#define MWX7925_RXD2_HDR_TRANS          (1u << 7)
#define MWX7925_RXD2_HDR_OFFSET_MASK    0x0000e000u
#define MWX7925_RXD2_HDR_OFFSET_SHIFT   13
#define MWX7925_RXD2_SEC_MODE_MASK      0x001f0000u
#define MWX7925_RXD2_SEC_MODE_SHIFT     16

#define MWX7925_RXD3_CH_FREQ_MASK       0x0000ff00u
#define MWX7925_RXD3_CH_FREQ_SHIFT      8
#define MWX7925_RXD3_ADDR_TYPE_MASK     0x00030000u
#define MWX7925_RXD3_ADDR_TYPE_SHIFT    16
#define MWX7925_RXD3_ADDR_U2M           0x1u
#define MWX7925_RXD3_FCS_ERR            (1u << 24)

/* RXD base header = 8 dwords (OpenBSD mt7925_mac_fill_rx: rxd += 8). */
#define MWX7925_RXD_BASE_BYTES          32u
#define MWX7925_RXD_GROUP_BYTES         16u
#define MWX7925_RXD_GROUP5_BYTES        96u  /* rxd += 24 dwords */

struct Mwx7925RxdInfo {
    uint16_t wlanIdx;
    uint8_t group1, group2, group3, group4, group5;
    uint8_t keyId;
    uint8_t bandIdx;
    uint8_t hdrTrans;
    uint8_t hdrOffset;
    uint8_t secMode;
    uint8_t chFreq;
    uint8_t addrType;
    uint8_t unicast;
    uint8_t fcsErr;
};

static inline void
mwx7925ParseRxd(uint32_t rxd1, uint32_t rxd2, uint32_t rxd3,
                struct Mwx7925RxdInfo *out)
{
    if (out == 0)
        return;
    out->wlanIdx = (uint16_t)(rxd1 & MWX7925_RXD1_WLAN_IDX_MASK);
    out->group1 = (rxd1 & MWX7925_RXD1_GROUP_1) != 0;
    out->group2 = (rxd1 & MWX7925_RXD1_GROUP_2) != 0;
    out->group3 = (rxd1 & MWX7925_RXD1_GROUP_3) != 0;
    out->group4 = (rxd1 & MWX7925_RXD1_GROUP_4) != 0;
    out->group5 = (rxd1 & MWX7925_RXD1_GROUP_5) != 0;
    out->keyId = (uint8_t)((rxd1 & MWX7925_RXD1_KEY_ID_MASK) >>
                           MWX7925_RXD1_KEY_ID_SHIFT);
    out->bandIdx = (uint8_t)((rxd1 & MWX7925_RXD1_BAND_IDX_MASK) >>
                             MWX7925_RXD1_BAND_IDX_SHIFT);
    out->hdrTrans = (rxd2 & MWX7925_RXD2_HDR_TRANS) != 0;
    out->hdrOffset = (uint8_t)((rxd2 & MWX7925_RXD2_HDR_OFFSET_MASK) >>
                               MWX7925_RXD2_HDR_OFFSET_SHIFT);
    out->secMode = (uint8_t)((rxd2 & MWX7925_RXD2_SEC_MODE_MASK) >>
                             MWX7925_RXD2_SEC_MODE_SHIFT);
    out->chFreq = (uint8_t)((rxd3 & MWX7925_RXD3_CH_FREQ_MASK) >>
                            MWX7925_RXD3_CH_FREQ_SHIFT);
    out->addrType = (uint8_t)((rxd3 & MWX7925_RXD3_ADDR_TYPE_MASK) >>
                              MWX7925_RXD3_ADDR_TYPE_SHIFT);
    out->unicast = out->addrType == MWX7925_RXD3_ADDR_U2M;
    out->fcsErr = (rxd3 & MWX7925_RXD3_FCS_ERR) != 0;
}

/*
 * Header offset before the 802.11 frame (OpenBSD mt7925_mac_fill_rx):
 * base 32B + 16B per set GROUP_4/1/2/3; GROUP_5 (only checked when GROUP_3
 * is set) adds 96B; padding adds 2*removePad bytes.  Returns -1 if the
 * resulting gap exceeds frameLen.
 */
static inline int
mwx7925RxdHeaderGap(uint32_t rxd1, uint8_t removePad, uint32_t frameLen)
{
    uint32_t gap = MWX7925_RXD_BASE_BYTES;
    if (rxd1 & MWX7925_RXD1_GROUP_4)
        gap += MWX7925_RXD_GROUP_BYTES;
    if (rxd1 & MWX7925_RXD1_GROUP_1)
        gap += MWX7925_RXD_GROUP_BYTES;
    if (rxd1 & MWX7925_RXD1_GROUP_2)
        gap += MWX7925_RXD_GROUP_BYTES;
    if (rxd1 & MWX7925_RXD1_GROUP_3) {
        gap += MWX7925_RXD_GROUP_BYTES;
        if (rxd1 & MWX7925_RXD1_GROUP_5)
            gap += MWX7925_RXD_GROUP5_BYTES;
    }
    gap += 2u * (uint32_t)removePad;
    if (gap > frameLen)
        return -1;
    return (int)gap;
}

/* ---- RXD0 / extra RXD1..4 fields (Linux mt76_connac3_mac.h) ---------- */
#define MWX7925_RXD0_LENGTH_MASK        0x0000ffffu
#define MWX7925_RXD0_PKT_FLAG_MASK      0x000f0000u
#define MWX7925_RXD0_PKT_FLAG_SHIFT     16
#define MWX7925_RXD0_ETH_TYPE_OFS_MASK  0x007f0000u
#define MWX7925_RXD0_ETH_TYPE_OFS_SHIFT 16
#define MWX7925_RXD0_PKT_TYPE_MASK      0xf8000000u
#define MWX7925_RXD0_PKT_TYPE_SHIFT     27
#define MWX7925_RXD0_SW_PKT_TYPE_MASK   0xffff0000u
#define MWX7925_RXD0_SW_PKT_TYPE_SHIFT  16
#define MWX7925_RXD0_SW_PKT_TYPE_MAP    0x380fu
#define MWX7925_RXD0_SW_PKT_TYPE_FRAME  0x3801u

#define MWX7925_RXD1_CM                  (1u << 23)
#define MWX7925_RXD1_CLM                 (1u << 24)
#define MWX7925_RXD1_ICV_ERR             (1u << 25)
#define MWX7925_RXD1_TKIP_MIC_ERR        (1u << 26)
#define MWX7925_RXD1_SPP_EN              (1u << 29)
#define MWX7925_RXD1_ADD_OM              (1u << 30)
#define MWX7925_RXD1_SEC_DONE            (1u << 31)

#define MWX7925_RXD2_BSSID_MASK         0x0000003fu
#define MWX7925_RXD2_MAC_HDR_LEN_MASK   0x00001f00u
#define MWX7925_RXD2_MAC_HDR_LEN_SHIFT  8
#define MWX7925_RXD2_MU_BAR             (1u << 21)
#define MWX7925_RXD2_SW_BIT             (1u << 22)
#define MWX7925_RXD2_AMSDU_ERR          (1u << 23)
#define MWX7925_RXD2_MAX_LEN_ERROR      (1u << 24)
#define MWX7925_RXD2_HDR_TRANS_ERROR    (1u << 25)
#define MWX7925_RXD2_INT_FRAME          (1u << 26)
#define MWX7925_RXD2_FRAG               (1u << 27)
#define MWX7925_RXD2_NULL_FRAME         (1u << 28)
#define MWX7925_RXD2_NDATA              (1u << 29)
#define MWX7925_RXD2_NON_AMPDU          (1u << 30)
#define MWX7925_RXD2_BF_REPORT          (1u << 31)

#define MWX7925_RXD3_RXV_SEQ_MASK       0x000000ffu
#define MWX7925_RXD3_HTC_VLD            (1u << 18)
#define MWX7925_RXD3_BEACON_MC          (1u << 20)
#define MWX7925_RXD3_BEACON_UC          (1u << 21)
#define MWX7925_RXD3_CO_ANT             (1u << 22)
#define MWX7925_RXD3_IP_SUM             (1u << 26)
#define MWX7925_RXD3_UDP_TCP_SUM        (1u << 27)
#define MWX7925_RXD3_VLAN2ETH           (1u << 31)

#define MWX7925_RXD4_PAYLOAD_FORMAT_MASK 0x00000003u
#define MWX7925_RXD4_FIRST_AMSDU_FRAME  3u  /* GENMASK(1,0): first/middle/last */
#define MWX7925_RXD4_MID_AMSDU_FRAME    2u  /* BIT(1) */
#define MWX7925_RXD4_LAST_AMSDU_FRAME   1u  /* BIT(0) */

/* Group 4 (starts after 8-DW base): RXD8..RXD11 */
#define MWX7925_RXD8_FRAME_CONTROL_MASK 0x0000ffffu
#define MWX7925_RXD10_SEQ_CTRL_MASK     0x0000ffffu
#define MWX7925_RXD10_QOS_CTL_MASK      0xffff0000u
#define MWX7925_RXD10_QOS_CTL_SHIFT     16

/* PRXV (Group 3, rxv[0..3]) */
#define MWX7925_PRXV_TX_RATE_MASK       0x0000007fu
#define MWX7925_PRXV_TX_DCM             (1u << 4)
#define MWX7925_PRXV_TX_ER_SU_106T      (1u << 5)
#define MWX7925_PRXV_NSTS_MASK          0x00000780u
#define MWX7925_PRXV_NSTS_SHIFT         7
#define MWX7925_PRXV_TXBF              (1u << 11)
#define MWX7925_PRXV_HT_AD_CODE        (1u << 12)
#define MWX7925_PRXV_HE_RU_ALLOC_MASK   0x7fc00000u
#define MWX7925_PRXV_HE_RU_ALLOC_SHIFT  22
#define MWX7925_PRXV_RCPI0_MASK         0x000000ffu
#define MWX7925_PRXV_RCPI1_MASK         0x0000ff00u
#define MWX7925_PRXV_RCPI2_MASK         0x00ff0000u
#define MWX7925_PRXV_RCPI3_MASK         0xff000000u
#define MWX7925_PRXV_RCPI_SHIFT(i)      (8u * (uint32_t)(i))
#define MWX7925_PRXV_HT_SHORT_GI_MASK   0x00000018u
#define MWX7925_PRXV_HT_SHORT_GI_SHIFT  3
#define MWX7925_PRXV_HT_STBC_MASK       0x00000600u
#define MWX7925_PRXV_HT_STBC_SHIFT      9
#define MWX7925_PRXV_TX_MODE_MASK       0x00007800u
#define MWX7925_PRXV_TX_MODE_SHIFT      11
#define MWX7925_PRXV_FRAME_MODE_MASK    0x00000007u
#define MWX7925_PRXV_DCM               (1u << 5)

struct Mwx7925RxdGroupInfo {
    /* RXD0..RXD4 base fields */
    uint16_t length;
    uint8_t pktFlag;
    uint8_t pktType;
    uint16_t swPktType;
    uint8_t ethTypeOffset;
    uint8_t payloadFormat;
    uint16_t wlanIdx;
    uint8_t group1, group2, group3, group4, group5;
    uint8_t keyId;
    uint8_t bandIdx;
    uint8_t cm, clm, icvErr, tkipMicErr, sppEn, addOm, secDone;
    uint8_t hdrTrans;
    uint8_t removePad;
    uint8_t secMode;
    uint8_t bssid;
    uint8_t macHdrLen;
    uint8_t muBar, swBit, amsduErr, maxLenError, hdrTransError, intFrame;
    uint8_t frag, nullFrame, ndata, nonAmpdu, bfReport;
    uint8_t rxvSeq;
    uint8_t chFreq;
    uint8_t addrType;
    uint8_t unicast;
    uint8_t fcsErr;
    uint8_t htcVld, beaconMc, beaconUc, coAnt, ipSum, udpTcpSum, vlan2eth;
    /* Group 4 */
    uint8_t hasGroup4;
    uint16_t frameControl;
    uint16_t seqCtrl;
    uint16_t qosCtrl;
    /* Group 1 */
    uint8_t hasGroup1;
    uint8_t iv[6];          /* status->iv order: data[5]..data[0] */
    /* Group 2 */
    uint8_t hasGroup2;
    uint32_t timestamp;
    uint8_t ampduDetails;   /* !(rxd2 & NON_AMPDU) */
    /* Group 3 (P-RXV) */
    uint8_t hasGroup3;
    uint32_t prxv0;
    uint32_t prxv2;
    uint32_t prxv3;
    uint8_t txRateIdx;
    uint8_t nss;
    uint8_t stbc;
    uint8_t shortGi;
    uint8_t txMode;
    uint8_t dcm;
    uint8_t frameMode;
    uint8_t txbf;
    uint8_t ldpc;
    uint16_t heRuAlloc;
    uint8_t rcpi[4];
    int8_t rssi[4];
    uint8_t hasGroup5;      /* C-RXV present (96B skipped, not decoded) */
    uint32_t group5Offset;
    uint32_t headerGap;
};

/* Linux to_rssi(): (rcpi - 220) / 2. */
static inline int8_t
mwx7925RxdRssiFromRcpi(uint8_t rcpi)
{
    return (int8_t)(((int)rcpi - 220) / 2);
}

/*
 * P10-4g: hardware-decryption predicate matching Linux mt7925_mac_fill_rx()
 * and WTL rxFrame(): a non-zero SEC_MODE (excluding BIP_CMAC_128) without
 * CM/CLM error means the payload was decrypted in hardware.  Do not rely on
 * RXD1 SEC_DONE (the Linux/WTL parsers never gate on it).
 */
#define MWX7925_RXD_SEC_CCMP            4u

static inline bool
mwx7925RxdDecrypted(const struct Mwx7925RxdGroupInfo *g)
{
    if (g == 0)
        return false;
    return g->secMode != 0u && g->secMode != 6u && !g->cm && !g->clm;
}

/*
 * P10-4w: translated (HDR_TRANS) RX security (Linux mt7925_mac_fill_rx,
 * WTLWireless rxTranslated): on an RSN link only frames the hardware
 * decrypted with the expected cipher (CCMP, the only cipher this driver
 * installs for MT7925) are accepted.  Open links (requireCcmp false) pass.
 */
static inline bool
mwx7925RxdHdrTransSecOk(const struct Mwx7925RxdGroupInfo *g,
                        bool requireCcmp)
{
    if (g == 0)
        return false;
    if (!requireCcmp)
        return true;
    return mwx7925RxdDecrypted(g) && g->secMode == MWX7925_RXD_SEC_CCMP;
}

/*
 * Parse the full RXD base + optional groups from a frame buffer starting at
 * RXD0.  Mirrors Linux mt7925_mac_fill_rx()/mt7925_mac_fill_rx_rate():
 *   base 8 DW -> [G4 4DW] -> [G1 4DW (IV)] -> [G2 4DW (TS/AMPDU)] ->
 *   [G3 4DW (P-RXV) -> [G5 24DW C-RXV skipped]] + 2*removePad padding.
 * Returns false on short/malformed group data or gap > len.
 */
static inline bool
mwx7925ParseRxdGroups(const uint8_t *buf, uint32_t len,
                      struct Mwx7925RxdGroupInfo *out)
{
    uint32_t rxd0, rxd1, rxd2, rxd3, rxd4, off, gap;
    if (buf == 0 || out == 0 || len < MWX7925_RXD_BASE_BYTES)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    rxd0 = mwx7925GetLe32(buf + 0);
    rxd1 = mwx7925GetLe32(buf + 4);
    rxd2 = mwx7925GetLe32(buf + 8);
    rxd3 = mwx7925GetLe32(buf + 12);
    rxd4 = mwx7925GetLe32(buf + 16);

    out->length = (uint16_t)(rxd0 & MWX7925_RXD0_LENGTH_MASK);
    out->pktFlag = (uint8_t)((rxd0 >> MWX7925_RXD0_PKT_FLAG_SHIFT) & 0xfu);
    out->pktType = (uint8_t)((rxd0 >> MWX7925_RXD0_PKT_TYPE_SHIFT) & 0x1fu);
    out->swPktType = (uint16_t)((rxd0 >> MWX7925_RXD0_SW_PKT_TYPE_SHIFT) & 0xffffu);
    out->ethTypeOffset = (uint8_t)((rxd0 >> MWX7925_RXD0_ETH_TYPE_OFS_SHIFT) & 0x7fu);
    out->payloadFormat = (uint8_t)(rxd4 & MWX7925_RXD4_PAYLOAD_FORMAT_MASK);

    out->wlanIdx = (uint16_t)(rxd1 & MWX7925_RXD1_WLAN_IDX_MASK);
    out->group1 = (rxd1 & MWX7925_RXD1_GROUP_1) != 0;
    out->group2 = (rxd1 & MWX7925_RXD1_GROUP_2) != 0;
    out->group3 = (rxd1 & MWX7925_RXD1_GROUP_3) != 0;
    out->group4 = (rxd1 & MWX7925_RXD1_GROUP_4) != 0;
    out->group5 = (rxd1 & MWX7925_RXD1_GROUP_5) != 0;
    out->keyId = (uint8_t)((rxd1 & MWX7925_RXD1_KEY_ID_MASK) >>
                           MWX7925_RXD1_KEY_ID_SHIFT);
    out->bandIdx = (uint8_t)((rxd1 & MWX7925_RXD1_BAND_IDX_MASK) >>
                             MWX7925_RXD1_BAND_IDX_SHIFT);
    out->cm = (rxd1 & MWX7925_RXD1_CM) != 0;
    out->clm = (rxd1 & MWX7925_RXD1_CLM) != 0;
    out->icvErr = (rxd1 & MWX7925_RXD1_ICV_ERR) != 0;
    out->tkipMicErr = (rxd1 & MWX7925_RXD1_TKIP_MIC_ERR) != 0;
    out->sppEn = (rxd1 & MWX7925_RXD1_SPP_EN) != 0;
    out->addOm = (rxd1 & MWX7925_RXD1_ADD_OM) != 0;
    out->secDone = (rxd1 & MWX7925_RXD1_SEC_DONE) != 0;

    out->hdrTrans = (rxd2 & MWX7925_RXD2_HDR_TRANS) != 0;
    out->removePad = (uint8_t)((rxd2 & MWX7925_RXD2_HDR_OFFSET_MASK) >>
                               MWX7925_RXD2_HDR_OFFSET_SHIFT);
    out->secMode = (uint8_t)((rxd2 & MWX7925_RXD2_SEC_MODE_MASK) >>
                             MWX7925_RXD2_SEC_MODE_SHIFT);
    out->bssid = (uint8_t)(rxd2 & MWX7925_RXD2_BSSID_MASK);
    out->macHdrLen = (uint8_t)((rxd2 & MWX7925_RXD2_MAC_HDR_LEN_MASK) >>
                               MWX7925_RXD2_MAC_HDR_LEN_SHIFT);
    out->muBar = (rxd2 & MWX7925_RXD2_MU_BAR) != 0;
    out->swBit = (rxd2 & MWX7925_RXD2_SW_BIT) != 0;
    out->amsduErr = (rxd2 & MWX7925_RXD2_AMSDU_ERR) != 0;
    out->maxLenError = (rxd2 & MWX7925_RXD2_MAX_LEN_ERROR) != 0;
    out->hdrTransError = (rxd2 & MWX7925_RXD2_HDR_TRANS_ERROR) != 0;
    out->intFrame = (rxd2 & MWX7925_RXD2_INT_FRAME) != 0;
    out->frag = (rxd2 & MWX7925_RXD2_FRAG) != 0;
    out->nullFrame = (rxd2 & MWX7925_RXD2_NULL_FRAME) != 0;
    out->ndata = (rxd2 & MWX7925_RXD2_NDATA) != 0;
    out->nonAmpdu = (rxd2 & MWX7925_RXD2_NON_AMPDU) != 0;
    out->bfReport = (rxd2 & MWX7925_RXD2_BF_REPORT) != 0;

    out->rxvSeq = (uint8_t)(rxd3 & MWX7925_RXD3_RXV_SEQ_MASK);
    out->chFreq = (uint8_t)((rxd3 & MWX7925_RXD3_CH_FREQ_MASK) >>
                            MWX7925_RXD3_CH_FREQ_SHIFT);
    out->addrType = (uint8_t)((rxd3 & MWX7925_RXD3_ADDR_TYPE_MASK) >>
                              MWX7925_RXD3_ADDR_TYPE_SHIFT);
    out->unicast = out->addrType == MWX7925_RXD3_ADDR_U2M;
    out->fcsErr = (rxd3 & MWX7925_RXD3_FCS_ERR) != 0;
    out->htcVld = (rxd3 & MWX7925_RXD3_HTC_VLD) != 0;
    out->beaconMc = (rxd3 & MWX7925_RXD3_BEACON_MC) != 0;
    out->beaconUc = (rxd3 & MWX7925_RXD3_BEACON_UC) != 0;
    out->coAnt = (rxd3 & MWX7925_RXD3_CO_ANT) != 0;
    out->ipSum = (rxd3 & MWX7925_RXD3_IP_SUM) != 0;
    out->udpTcpSum = (rxd3 & MWX7925_RXD3_UDP_TCP_SUM) != 0;
    out->vlan2eth = (rxd3 & MWX7925_RXD3_VLAN2ETH) != 0;

    off = MWX7925_RXD_BASE_BYTES;
    if (out->group4) {
        uint32_t v0, v2;
        if (off + MWX7925_RXD_GROUP_BYTES > len)
            return false;
        v0 = mwx7925GetLe32(buf + off);
        v2 = mwx7925GetLe32(buf + off + 8);
        out->hasGroup4 = 1;
        out->frameControl = (uint16_t)(v0 & MWX7925_RXD8_FRAME_CONTROL_MASK);
        out->seqCtrl = (uint16_t)(v2 & MWX7925_RXD10_SEQ_CTRL_MASK);
        out->qosCtrl = (uint16_t)((v2 & MWX7925_RXD10_QOS_CTL_MASK) >>
                                  MWX7925_RXD10_QOS_CTL_SHIFT);
        off += MWX7925_RXD_GROUP_BYTES;
    }
    if (out->group1) {
        uint32_t i;
        if (off + MWX7925_RXD_GROUP_BYTES > len)
            return false;
        out->hasGroup1 = 1;
        for (i = 0; i < 6u; i++)
            out->iv[i] = buf[off + (5u - i)];
        off += MWX7925_RXD_GROUP_BYTES;
    }
    if (out->group2) {
        if (off + MWX7925_RXD_GROUP_BYTES > len)
            return false;
        out->hasGroup2 = 1;
        out->timestamp = mwx7925GetLe32(buf + off);
        out->ampduDetails = !out->nonAmpdu;
        off += MWX7925_RXD_GROUP_BYTES;
    }
    if (out->group3) {
        uint32_t v0, v2, v3;
        if (off + MWX7925_RXD_GROUP_BYTES > len)
            return false;
        out->hasGroup3 = 1;
        out->prxv0 = v0 = mwx7925GetLe32(buf + off);
        out->prxv2 = v2 = mwx7925GetLe32(buf + off + 8);
        out->prxv3 = v3 = mwx7925GetLe32(buf + off + 12);
        out->txRateIdx = (uint8_t)(v0 & MWX7925_PRXV_TX_RATE_MASK);
        out->nss = (uint8_t)(((v0 & MWX7925_PRXV_NSTS_MASK) >>
                              MWX7925_PRXV_NSTS_SHIFT) + 1u);
        out->txbf = (v0 & MWX7925_PRXV_TXBF) != 0;
        out->ldpc = (v0 & MWX7925_PRXV_HT_AD_CODE) != 0;
        out->stbc = (uint8_t)((v2 & MWX7925_PRXV_HT_STBC_MASK) >>
                              MWX7925_PRXV_HT_STBC_SHIFT);
        out->shortGi = (uint8_t)((v2 & MWX7925_PRXV_HT_SHORT_GI_MASK) >>
                                 MWX7925_PRXV_HT_SHORT_GI_SHIFT);
        out->txMode = (uint8_t)((v2 & MWX7925_PRXV_TX_MODE_MASK) >>
                                MWX7925_PRXV_TX_MODE_SHIFT);
        out->dcm = (v2 & MWX7925_PRXV_DCM) != 0;
        out->frameMode = (uint8_t)(v2 & MWX7925_PRXV_FRAME_MODE_MASK);
        out->heRuAlloc = (uint16_t)((v2 & MWX7925_PRXV_HE_RU_ALLOC_MASK) >>
                                    MWX7925_PRXV_HE_RU_ALLOC_SHIFT);
        for (uint32_t i = 0; i < 4u; i++) {
            out->rcpi[i] = (uint8_t)((v3 >> MWX7925_PRXV_RCPI_SHIFT(i)) &
                                     0xffu);
            out->rssi[i] = mwx7925RxdRssiFromRcpi(out->rcpi[i]);
        }
        off += MWX7925_RXD_GROUP_BYTES;
        if (out->group5) {
            if (off + MWX7925_RXD_GROUP5_BYTES > len)
                return false;
            out->hasGroup5 = 1;
            out->group5Offset = off;
            off += MWX7925_RXD_GROUP5_BYTES;
        }
    }
    gap = off + 2u * (uint32_t)out->removePad;
    if (gap > len)
        return false;
    out->headerGap = gap;
    return true;
}

#endif /* Mwx7925Rxd_h */
