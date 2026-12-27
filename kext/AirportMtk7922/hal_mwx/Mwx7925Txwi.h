/*
 * Mwx7925Txwi.h — P10 Connac3 (MT7925) TXWI (8-dword TX descriptor) builder.
 *
 * Pure re-implementation of Linux mt7925_mac.c:
 *   mt7925_mac_write_txwi()
 *   mt7925_mac_write_txwi_80211()
 *   mt7925_mac_write_txwi_8023()
 * plus mt76_connac3_mac.h TXD0..7 layout (see Mwx7925Txd.h).
 *
 * The builder produces the eight 32-bit descriptor words (TXD0..TXD7) for
 * one 802.11 or 802.3 (HW_80211_ENCAP) frame.  Values are host-order
 * integers equal to the little-endian word values placed on the ring
 * (use mwx7925TxwiToBytes() for serialization).  Intentional Linux
 * overlays are preserved: MT_TXD1_BIP shares bit 24 with MT_TXD1_TID and
 * MT_TXD1_HDR_INFO shares bits 20..16 with MT_TXD1_ETH_802_3.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Txwi_h
#define Mwx7925Txwi_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Txd.h"
#include "Mwx7925Mcu.h"

#define MWX7925_TXWI_DWORDS             8u
#define MWX7925_TXWI_BYTES              32u     /* MT_TXD_SIZE */
#define MWX7925_TXWI_MAX_WMM_SETS       4u      /* MT76_CONNAC_MAX_WMM_SETS */
#define MWX7925_TXWI_BASIC_RATES_TBL    14u     /* MT792x_BASIC_RATES_TBL */
#define MWX7925_TXWI_PKTID_FIRST        3u      /* MT_PACKET_ID_FIRST */
#define MWX7925_TXWI_TX_NORMAL          0u      /* MT_TX_NORMAL */
#define MWX7925_TXWI_TX_TIMING          1u      /* MT_TX_TIMING */
#define MWX7925_TXWI_TX_ADDBA           2u      /* MT_TX_ADDBA */
#define MWX7925_TXWI_NAN_MAX_TX_TIME    46u     /* NAN_MGMT_MAX_TX_TIME */
#define MWX7925_TXWI_ETH_P_802_3_MIN    0x0600u

/* 802.11 frame control helpers (little-endian host order fc). */
#define MWX7925_FC_FTYPE_MASK           0x000cu
#define MWX7925_FC_STYPE_MASK           0x00f0u
#define MWX7925_FC_FTYPE_MGMT           0x0000u
#define MWX7925_FC_FTYPE_CTL            0x0004u
#define MWX7925_FC_FTYPE_DATA           0x0008u
#define MWX7925_FC_STYPE_BEACON         0x0080u
#define MWX7925_FC_STYPE_ACTION         0x00d0u
#define MWX7925_FTYPE_DATA_VAL          2u      /* IEEE80211_FTYPE_DATA >> 2 */
#define MWX7925_STYPE_QOS_DATA_VAL      8u      /* IEEE80211_STYPE_QOS_DATA >> 4 */
#define MWX7925_QOS_CTL_TID_MASK        0x000fu

/* WLAN_CATEGORY_BACK / WLAN_ACTION_ADDBA_REQ */
#define MWX7925_CATEGORY_BACK           3u
#define MWX7925_ACTION_ADDBA_REQ        0u

struct Mwx7925TxwiFrame {
    const uint8_t *data;    /* frame start: 802.11 hdr or 802.3 ethernet */
    uint32_t len;           /* whole frame length (skb->len), excludes TXD */
    uint16_t fc;            /* 802.11 frame control, host order */
    uint8_t hdrLen;         /* 802.11 header length in bytes */
    uint8_t tid;            /* skb->priority & 0xf */
    uint16_t seqCtrl;       /* injected: hdr seq_ctrl or BAR start_seq_num */
    bool multicast;         /* addr1 is multicast */
    bool is8023;            /* IEEE80211_TX_CTL_HW_80211_ENCAP */
    bool staWme;            /* 802.3: STA is WME -> QoS data subtype */
    bool useMinRate;        /* IEEE80211_TX_CTL_USE_MINRATE */
    bool injected;          /* IEEE80211_TX_CTL_INJECTED */
    bool robustMgmt;        /* 802.11 robust management frame */
};

struct Mwx7925TxwiParams {
    struct Mwx7925TxwiFrame frame;
    uint16_t wlanIdx;       /* wcid->idx (12 bits) */
    uint8_t omacIdx;        /* mvif->omac_idx (6 bits) */
    uint8_t bandIdx;        /* mvif->band_idx; 0xff = BAND_AUTO */
    uint8_t wmmIdx;         /* mvif->wmm_idx (0..3) */
    uint8_t ac;             /* skb_get_queue_mapping(), 0..3 */
    uint8_t pid;            /* packet id (MT_TXD5_PID) */
    bool psd;               /* qid >= MT_TXQ_PSD */
    bool deauthOnAc;        /* station MLD assoc deauth bypasses PSD */
    bool beacon;            /* BSS_CHANGED_BEACON or BEACON_ENABLED */
    bool inbandDisc;        /* UNSOL_BCAST_PROBE_RESP or FILS_DISCOVERY */
    bool nanVif;            /* vif->type == NL80211_IFTYPE_NAN */
    bool noAck;             /* IEEE80211_TX_CTL_NO_ACK */
    bool wcidAmsdu;         /* wcid->amsdu */
    bool hasKey;            /* encrypted (key != NULL) */
    bool keyAesCmac;        /* key->cipher == WLAN_CIPHER_SUITE_AES_CMAC */
    bool vifPresent;        /* mvif != NULL */
    bool vifMld;            /* ieee80211_vif_is_mld(vif) */
    uint8_t mcastRatesIdx;  /* mvif->mcast_rates_idx */
    uint8_t beaconRatesIdx; /* mvif->beacon_rates_idx */
    uint8_t basicRatesIdx;  /* mvif->basic_rates_idx */
    bool isMmio;            /* true for PCIe/MMIO (MT_TX_TYPE_CT) */
    bool isMt7928;          /* MT7928 flavor (MSDU_CNT_V2 / BW_V2) */
};

struct Mwx7925Txwi {
    uint32_t d[MWX7925_TXWI_DWORDS];
};

static inline bool
mwx7925TxwiIsAction(const struct Mwx7925TxwiFrame *f)
{
    return f && (f->fc & 0x00fcu) == MWX7925_FC_STYPE_ACTION;
}

static inline bool
mwx7925TxwiIsAddbaReq(const struct Mwx7925TxwiFrame *f)
{
    if (!mwx7925TxwiIsAction(f) || !f->data || f->len < 26u)
        return false;
    return f->data[24] == MWX7925_CATEGORY_BACK &&
           f->data[25] == MWX7925_ACTION_ADDBA_REQ;
}

static inline bool
mwx7925TxwiIsBeacon(uint16_t fc)
{
    return (fc & 0x00fcu) == MWX7925_FC_STYPE_BEACON;
}

static inline bool
mwx7925TxwiIsMgmt(uint16_t fc)
{
    return (fc & MWX7925_FC_FTYPE_MASK) == MWX7925_FC_FTYPE_MGMT;
}

static inline bool
mwx7925TxwiIsData(uint16_t fc)
{
    return (fc & MWX7925_FC_FTYPE_MASK) == MWX7925_FC_FTYPE_DATA;
}

/*
 * P10-4v: TXS request policy shared with the MT7922 path: control/management
 * frames up to 200 bytes ask for a TX status; DATA frames ask only while an
 * ICMP ping is pending (or diagnostics force it).  Requesting TXS for every
 * small DATA frame gives PID >= MT_PACKET_ID_FIRST, which sets BA_DISABLE
 * and prevents TX A-MPDU aggregation of TCP ACKs while flooding the MCU
 * ring with TXS records.
 */
static inline bool
mwx7925TxwiWantStatus(bool isData, uint32_t len, bool icmpPending,
                      bool noStatus, bool forceStatus)
{
    if (len > 200u)
        return false;
    if (!isData)
        return true;
    return (icmpPending && !noStatus) || forceStatus;
}

/*
 * Build TXD0..TXD7.  Returns false on null args or values that cannot be
 * represented in the descriptor fields.
 */
static inline bool
mwx7925TxwiBuild(const struct Mwx7925TxwiParams *p, struct Mwx7925Txwi *out)
{
    const struct Mwx7925TxwiFrame *f;
    uint32_t txd0, txd1, txd2, txd3, txd5, txd6;
    uint8_t p_fmt, q_idx;
    uint32_t total;

    if (!p || !out)
        return false;
    f = &p->frame;
    if (!f->data)
        return false;
    if (f->len > 0xffffu - MWX7925_TXWI_BYTES)
        return false;
    if (p->wlanIdx > 0x0fffu)
        return false;
    if (p->ac > 3u || p->wmmIdx > (MWX7925_TXWI_MAX_WMM_SETS - 1u))
        return false;

    if (f->is8023) {
        if (f->len < 14u)
            return false;
    } else {
        if (f->hdrLen == 0u || (f->hdrLen & 1u) ||
            f->hdrLen > 62u)
            return false;
    }

    /* Queue / packet format selection (Linux mt7925_mac_write_txwi). */
    if (p->inbandDisc) {
        p_fmt = MWX7925_TX_TYPE_FW;
        q_idx = MWX7925_LMAC_ALTX0;
    } else if (p->beacon) {
        p_fmt = MWX7925_TX_TYPE_FW;
        q_idx = MWX7925_LMAC_BCN0;
    } else if (p->psd && !p->deauthOnAc) {
        p_fmt = p->isMmio ? MWX7925_TX_TYPE_CT : MWX7925_TX_TYPE_SF;
        q_idx = MWX7925_LMAC_ALTX0;
    } else {
        p_fmt = p->isMmio ? MWX7925_TX_TYPE_CT : MWX7925_TX_TYPE_SF;
        q_idx = (uint8_t)(p->wmmIdx * MWX7925_TXWI_MAX_WMM_SETS + (3u - p->ac));
    }

    total = f->len + MWX7925_TXWI_BYTES;
    txd0 = mwx7925Txd0((uint16_t)total, p_fmt, q_idx);

    txd1 = ((uint32_t)p->wlanIdx & MWX7925_TXD1_WLAN_IDX_MASK) |
           (((uint32_t)p->omacIdx & 0x3fu) << MWX7925_TXD1_OWN_MAC_SHIFT);
    /* 0xff means BAND_AUTO to firmware; TGID cannot encode it. */
    if (p->bandIdx && p->bandIdx != 0xffu)
        txd1 |= (((uint32_t)p->bandIdx & 0x3u) << MWX7925_TXD1_TGID_SHIFT);
    txd2 = 0;

    txd3 = (15u << MWX7925_TXD3_REM_TX_COUNT_SHIFT);

    /* NAN unicast management: extend retry budget and bound TX time. */
    if (p->nanVif && !f->is8023 && mwx7925TxwiIsMgmt(f->fc) &&
        !f->multicast) {
        txd3 = (31u << MWX7925_TXD3_REM_TX_COUNT_SHIFT);
        txd2 |= ((uint32_t)MWX7925_TXWI_NAN_MAX_TX_TIME <<
                 MWX7925_TXD2_MAX_TX_TIME_SHIFT);
    }

    if (p->hasKey)
        txd3 |= MWX7925_TXD3_PROTECT_FRAME;
    if (p->noAck)
        txd3 |= MWX7925_TXD3_NO_ACK;
    if (p->wcidAmsdu)
        txd3 |= MWX7925_TXD3_HW_AMSDU;

    txd5 = ((uint32_t)p->pid & MWX7925_TXD5_PID_MASK);
    if (p->pid >= MWX7925_TXWI_PKTID_FIRST) {
        txd5 |= MWX7925_TXD5_TX_STATUS_HOST;
        txd3 |= MWX7925_TXD3_BA_DISABLE;
        txd3 &= ~MWX7925_TXD3_HW_AMSDU;
    }

    if (p->isMt7928)
        txd6 = MWX7925_TXD6_DAS |
               (1u << MWX7925_TXD6_MSDU_CNT_V2_SHIFT);
    else
        txd6 = MWX7925_TXD6_DAS |
               (1u << MWX7925_TXD6_MSDU_CNT_SHIFT);
    if (p->vifPresent &&
        (!p->vifMld ||
         (q_idx >= MWX7925_LMAC_ALTX0 && q_idx <= MWX7925_LMAC_BCN0)))
        txd6 |= MWX7925_TXD6_DIS_MAT;

    if (f->is8023) {
        /* mt7925_mac_write_txwi_8023 */
        uint16_t ethertype = (uint16_t)(((uint16_t)f->data[12] << 8) |
                                        (uint16_t)f->data[13]);
        uint32_t val = ((uint32_t)(f->tid & MWX7925_QOS_CTL_TID_MASK) <<
                        MWX7925_TXD1_TID_SHIFT) |
                       MWX7925_HDR_FMT_802_3 << MWX7925_TXD1_HDR_FORMAT_SHIFT;
        uint8_t fc_type = MWX7925_FTYPE_DATA_VAL;
        uint8_t fc_stype = f->staWme ? MWX7925_STYPE_QOS_DATA_VAL : 0u;

        if (ethertype >= MWX7925_TXWI_ETH_P_802_3_MIN)
            val |= MWX7925_TXD1_ETH_802_3;
        txd1 |= val;
        txd2 |= mwx7925Txd2(fc_type, fc_stype);
    } else {
        /* mt7925_mac_write_txwi_80211 */
        uint16_t fc = f->fc;
        uint8_t tid = (uint8_t)(f->tid & MWX7925_QOS_CTL_TID_MASK);
        uint32_t val;
        uint8_t fc_type, fc_stype;

        if (mwx7925TxwiIsAddbaReq(f))
            tid = MWX7925_TXWI_TX_ADDBA;
        else if (mwx7925TxwiIsMgmt(fc))
            tid = MWX7925_TXWI_TX_NORMAL;

        val = ((uint32_t)(f->hdrLen / 2u) << MWX7925_TXD1_HDR_INFO_SHIFT) |
              ((uint32_t)tid << MWX7925_TXD1_TID_SHIFT) |
              (MWX7925_HDR_FMT_802_11 << MWX7925_TXD1_HDR_FORMAT_SHIFT);

        if (!mwx7925TxwiIsData(fc) || f->multicast || f->useMinRate)
            val |= MWX7925_TXD1_FIXED_RATE;

        if (p->hasKey && f->multicast && f->robustMgmt && p->keyAesCmac) {
            val |= MWX7925_TXD1_BIP;
            txd3 &= ~MWX7925_TXD3_PROTECT_FRAME;
        }
        txd1 |= val;

        fc_type = (uint8_t)((fc & MWX7925_FC_FTYPE_MASK) >> 2);
        fc_stype = (uint8_t)((fc & MWX7925_FC_STYPE_MASK) >> 4);
        txd2 |= mwx7925Txd2(fc_type, fc_stype);

        if (p->isMt7928 && mwx7925TxwiIsMgmt(fc))
            txd3 &= ~MWX7925_TXD3_HW_AMSDU;

        if (f->multicast)
            txd3 |= MWX7925_TXD3_BCM;
        if (mwx7925TxwiIsBeacon(fc))
            txd3 |= MWX7925_TXD3_REM_TX_COUNT_MASK;

        if (f->injected) {
            uint16_t sn = (uint16_t)((f->seqCtrl & 0xfff0u) >> 4);
            txd3 |= MWX7925_TXD3_SN_VALID |
                    (uint32_t)sn << MWX7925_TXD3_SEQ_SHIFT;
            txd3 &= ~MWX7925_TXD3_HW_AMSDU;
        }
    }

    if (txd1 & MWX7925_TXD1_FIXED_RATE) {
        uint8_t idx = MWX7925_TXWI_BASIC_RATES_TBL;
        if (p->vifPresent) {
            if (f->multicast && p->mcastRatesIdx)
                idx = p->mcastRatesIdx;
            else if (p->beacon && p->beaconRatesIdx)
                idx = p->beaconRatesIdx;
            else
                idx = p->basicRatesIdx;
        }
        txd6 |= (((uint32_t)idx & 0x3fu) << MWX7925_TXD6_TX_RATE_SHIFT);
        if (p->isMt7928)
            txd6 |= (8u << MWX7925_TXD6_BW_SHIFT);
        txd3 |= MWX7925_TXD3_BA_DISABLE;
    }

    out->d[0] = txd0;
    out->d[1] = txd1;
    out->d[2] = txd2;
    out->d[3] = txd3;
    out->d[4] = 0;
    out->d[5] = txd5;
    out->d[6] = txd6;
    out->d[7] = 0;
    return true;
}

static inline void
mwx7925TxwiToBytes(const struct Mwx7925Txwi *txwi, uint8_t out[32])
{
    uint32_t i;
    for (i = 0; i < MWX7925_TXWI_DWORDS; i++)
        mwx7925PutLe32(out + i * 4u, txwi->d[i]);
}

#endif /* Mwx7925Txwi_h */
