/*
 * Mwx7925Mcu.h — P10 Connac3 (MT7925) MCU transport helpers.
 *
 * Cross-checked against Linux mt7925_mcu.c (mt7925_mcu_fill_message,
 * mt7925_mcu_parse_response), mt7925_mcu.h (struct mt7925_mcu_rxd,
 * scan TLVs), mt76_connac_mcu.h (mt76_connac2_mcu_txd/uni_txd, tlv,
 * command/event IDs) and OpenBSD if_mwxreg.h/if_mwx.c (mwx_mcu_txd,
 * mwx_uni_txd, mwx_mcu_rxd, mt7925_mcu_hw_scan).
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Mcu_h
#define Mwx7925Mcu_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Txd.h"

#define MWX7925_PACKED __attribute__((packed))

/* ---- descriptor sizes -------------------------------------------------- */
#define MWX7925_MCU_RXD_BASE_BYTES      32u  /* Connac3 rxd[8] */
#define MWX7925_MCU_RXD_HDR_BYTES       12u  /* len..s2d_index */
#define MWX7925_MCU_RXD_FIXED_SIZE      44u  /* base + hdr, TLV at 44 */
#define MWX7925_MCU_SCAN_DONE_TLV_OFFSET 48u /* RXD + 4 (scan work pulls +4) */
#define MWX7925_MCU_UNI_TXD_SIZE        48u
#define MWX7925_MCU_TXD_SIZE            64u
#define MWX7925_TLV_HDR_BYTES           4u

#define MWX7925_MCU_PKT_ID              0xa0u
#define MWX7925_MCU_TX_PORT_IDX_LMAC    0u
#define MWX7925_MCU_TX_PORT_IDX_MCU     1u
#define MWX7925_MCU_PQ_ID(p, q)         ((((uint32_t)(p)) << 15) | \
                                         (((uint32_t)(q)) << 10))

/* ---- s2d_index and command option bits -------------------------------- */
#define MWX7925_MCU_S2D_H2N             0u
#define MWX7925_MCU_S2D_C2N             1u
#define MWX7925_MCU_S2D_H2C             2u
#define MWX7925_MCU_S2D_H2N_AND_H2C     3u

#define MWX7925_MCU_CMD_ACK             (1u << 0)
#define MWX7925_MCU_CMD_UNI             (1u << 1)
#define MWX7925_MCU_CMD_SET             (1u << 2)
#define MWX7925_MCU_UNI_EXT_ACK         (MWX7925_MCU_CMD_ACK | \
                                         MWX7925_MCU_CMD_UNI | \
                                         MWX7925_MCU_CMD_SET)   /* 0x7 */
#define MWX7925_MCU_UNI_QUERY_ACK       (MWX7925_MCU_CMD_ACK | \
                                         MWX7925_MCU_CMD_UNI)   /* 0x3 */

/* RXD option bits (same numeric values as Linux enum) */
#define MWX7925_MCU_UNI_CMD_EVENT       (1u << 1)
#define MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT (1u << 2)

/* ---- command field encoding ------------------------------------------- */
#define MWX7925_MCU_CMD_ID_MASK         0x000000ffu
#define MWX7925_MCU_CMD_EXT_ID_MASK     0x0000ff00u
#define MWX7925_MCU_CMD_QUERY_BIT       (1u << 16)
#define MWX7925_MCU_CMD_UNI_BIT         (1u << 17)
#define MWX7925_MCU_CMD_CE_BIT          (1u << 18)
#define MWX7925_MCU_CMD_WA_BIT          (1u << 19)
#define MWX7925_MCU_CMD_WM_BIT          (1u << 20)

#define MWX7925_MCU_CMD(id)             ((uint32_t)(id) & MWX7925_MCU_CMD_ID_MASK)
#define MWX7925_MCU_EXT_CMD(ext)        (MWX7925_MCU_CMD_EXT_CID | \
                                         (((uint32_t)(ext) & 0xffu) << 8))
#define MWX7925_MCU_EXT_QUERY(ext)      (MWX7925_MCU_EXT_CMD(ext) | \
                                         MWX7925_MCU_CMD_QUERY_BIT)
#define MWX7925_MCU_UNI_CMD(id)         (MWX7925_MCU_CMD_UNI_BIT | \
                                         ((uint32_t)(id) & MWX7925_MCU_CMD_ID_MASK))
#define MWX7925_MCU_UNI_QUERY(id)       (MWX7925_MCU_UNI_CMD(id) | \
                                         MWX7925_MCU_CMD_QUERY_BIT)
#define MWX7925_MCU_CE_CMD(id)          (MWX7925_MCU_CMD_CE_BIT | \
                                         ((uint32_t)(id) & MWX7925_MCU_CMD_ID_MASK))
#define MWX7925_MCU_CE_QUERY(id)        (MWX7925_MCU_CE_CMD(id) | \
                                         MWX7925_MCU_CMD_QUERY_BIT)
#define MWX7925_MCU_WA_CMD(id)          (MWX7925_MCU_CMD(id) | \
                                         MWX7925_MCU_CMD_WA_BIT)

#define MWX7925_MCU_CMD_EXT_CID         0xedu
#define MWX7925_MCU_CMD_FW_SCATTER      0xeeu
#define MWX7925_MCU_CMD_RESTART_DL_REQ  0xefu

/* ---- non-UNI command IDs ---------------------------------------------- */
#define MWX7925_MCU_CMD_TARGET_ADDRESS_LEN_REQ 0x01u
#define MWX7925_MCU_CMD_FW_START_REQ          0x02u
#define MWX7925_MCU_CMD_INIT_ACCESS_REG       0x03u
#define MWX7925_MCU_CMD_NIC_POWER_CTRL        0x04u
#define MWX7925_MCU_CMD_PATCH_START_REQ       0x05u
#define MWX7925_MCU_CMD_PATCH_FINISH_REQ      0x07u
#define MWX7925_MCU_CMD_PATCH_SEM_CONTROL     0x10u
#define MWX7925_MCU_CMD_WA_PARAM             0xc4u

/* ---- UNI command IDs (payload of MCU_UNI_CMD(id)) --------------------- */
#define MWX7925_MCU_UNI_ID_DEV_INFO_UPDATE   0x01u
#define MWX7925_MCU_UNI_ID_BSS_INFO_UPDATE   0x02u
#define MWX7925_MCU_UNI_ID_STA_REC_UPDATE    0x03u
#define MWX7925_MCU_UNI_ID_EDCA_UPDATE       0x04u
#define MWX7925_MCU_UNI_ID_SUSPEND           0x05u
#define MWX7925_MCU_UNI_ID_OFFLOAD           0x06u
#define MWX7925_MCU_UNI_ID_HIF_CTRL          0x07u
#define MWX7925_MCU_UNI_ID_BAND_CONFIG       0x08u
#define MWX7925_MCU_UNI_ID_WSYS_CONFIG       0x0bu
#define MWX7925_MCU_UNI_ID_CHIP_CONFIG       0x0eu
#define MWX7925_MCU_UNI_ID_SET_DOMAIN_INFO   0x15u
#define MWX7925_MCU_UNI_ID_SCAN_REQ          0x16u
#define MWX7925_MCU_UNI_ID_SNIFFER           0x24u
#define MWX7925_MCU_UNI_ID_EFUSE_CTRL        0x2du
#define MWX7925_MCU_UNI_ID_TESTMODE_RX_STAT  0x32u
#define MWX7925_MCU_UNI_ID_TESTMODE_CTRL     0x46u

#define MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_DEV_INFO_UPDATE)
#define MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_BSS_INFO_UPDATE)
#define MWX7925_MCU_UNI_CMD_STA_REC_UPDATE \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_STA_REC_UPDATE)
#define MWX7925_MCU_UNI_CMD_EDCA_UPDATE \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_EDCA_UPDATE)
#define MWX7925_MCU_UNI_CMD_SUSPEND \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_SUSPEND)
#define MWX7925_MCU_UNI_CMD_OFFLOAD \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_OFFLOAD)
#define MWX7925_MCU_UNI_CMD_HIF_CTRL \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_HIF_CTRL)
#define MWX7925_MCU_UNI_CMD_BAND_CONFIG \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_BAND_CONFIG)
#define MWX7925_MCU_UNI_CMD_WSYS_CONFIG \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_WSYS_CONFIG)
#define MWX7925_MCU_UNI_CMD_CHIP_CONFIG \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_CHIP_CONFIG)
#define MWX7925_MCU_UNI_CMD_SET_DOMAIN_INFO \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_SET_DOMAIN_INFO)
#define MWX7925_MCU_UNI_CMD_SCAN_REQ \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_SCAN_REQ)
#define MWX7925_MCU_UNI_CMD_SNIFFER \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_SNIFFER)
#define MWX7925_MCU_UNI_CMD_EFUSE_CTRL \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_EFUSE_CTRL)

/* ---- event IDs (rxd->eid) --------------------------------------------- */
#define MWX7925_MCU_UNI_EVENT_RESULT          0x01u
#define MWX7925_MCU_UNI_EVENT_HIF_CTRL        0x03u
#define MWX7925_MCU_UNI_EVENT_FW_LOG_2_HOST   0x04u
#define MWX7925_MCU_UNI_EVENT_ACCESS_REG      0x06u
#define MWX7925_MCU_UNI_EVENT_IE_COUNTDOWN    0x09u
#define MWX7925_MCU_UNI_EVENT_COREDUMP        0x0au
#define MWX7925_MCU_UNI_EVENT_BSS_BEACON_LOSS 0x0cu
#define MWX7925_MCU_UNI_EVENT_PS_SYNC         0x0du
#define MWX7925_MCU_UNI_EVENT_SCAN_DONE       0x0eu
#define MWX7925_MCU_UNI_EVENT_RDD_REPORT      0x11u
#define MWX7925_MCU_UNI_EVENT_SAP             0x1cu
#define MWX7925_MCU_UNI_EVENT_ROC             0x27u
#define MWX7925_MCU_UNI_EVENT_MBMC            0x28u
#define MWX7925_MCU_UNI_EVENT_BSS_IS_ABSENCE  0x29u
#define MWX7925_MCU_UNI_EVENT_TX_DONE         0x2du
#define MWX7925_MCU_UNI_EVENT_THERMAL         0x35u
#define MWX7925_MCU_UNI_EVENT_RSSI_MONITOR    0x41u
#define MWX7925_MCU_UNI_EVENT_NIC_CAPAB       0x43u
#define MWX7925_MCU_UNI_EVENT_NAN             0x56u
#define MWX7925_MCU_UNI_EVENT_WED_RRO         0x57u
#define MWX7925_MCU_UNI_EVENT_PER_STA_INFO    0x6du
#define MWX7925_MCU_UNI_EVENT_ALL_STA_INFO    0x6eu
#define MWX7925_MCU_UNI_EVENT_SDO             0x83u
#define MWX7925_MCU_EXT_EVENT_RATE_REPORT     0x87u
#define MWX7925_MCU_EVENT_COREDUMP             0xf0u

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925McuRxdHdr {
    uint16_t len;
    uint16_t pktTypeId;
    uint8_t eid;
    uint8_t seq;
    uint8_t option;
    uint8_t rsv;
    uint8_t extEid;
    uint8_t rsv1[2];
    uint8_t s2dIndex;
} MWX7925_PACKED;

struct Mwx7925McuUniTxd {
    uint32_t txd[8];
    uint16_t len;
    uint16_t cid;
    uint8_t rsv;
    uint8_t pktType;
    uint8_t fragN;
    uint8_t seq;
    uint16_t checksum;
    uint8_t s2dIndex;
    uint8_t option;
    uint8_t rsv1[4];
} MWX7925_PACKED;

struct Mwx7925McuTxd {
    uint32_t txd[8];
    uint16_t len;
    uint16_t pqId;
    uint8_t cid;
    uint8_t pktType;
    uint8_t setQuery;
    uint8_t seq;
    uint8_t ucD2b0Rev;
    uint8_t extCid;
    uint8_t s2dIndex;
    uint8_t extCidAck;
    uint32_t rsv[5];
} MWX7925_PACKED;

struct Mwx7925TlvHdr {
    uint16_t tag;
    uint16_t len;
} MWX7925_PACKED;

struct Mwx7925McuUniEvent {
    uint8_t cid;
    uint8_t pad[3];
    uint32_t status;
} MWX7925_PACKED;

struct Mwx7925ScanHdr {
    uint8_t seqNum;      /* bit7 = band_idx (Linux) */
    uint8_t bssIdx;
    uint16_t tlvNum;     /* Linux scan_hdr_tlv names this pad[2] */
} MWX7925_PACKED;

struct Mwx7925ScanReqTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t scanType;
    uint8_t probeReqNum;
    uint8_t scanFunc;
    uint8_t srcMask;
    uint16_t channelMinDwellTime;
    uint16_t channelDwellTime;
    uint16_t timeoutValue;
    uint16_t probeDelayTime;
    uint32_t funcMaskExt;
} MWX7925_PACKED;

struct Mwx7925ScanSsid {
    uint32_t ssidLen;
    uint8_t ssid[32];
} MWX7925_PACKED;

struct Mwx7925ScanSsidTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t ssidType;
    uint8_t ssidsNum;
    uint8_t isShortSsid;
    uint8_t pad;
    struct Mwx7925ScanSsid ssids[10];
} MWX7925_PACKED;

struct Mwx7925ScanBssidTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t bssid[6];
    uint8_t matchCh;
    uint8_t matchSsidInd;
    uint8_t rcpi;
    uint8_t matchShortSsidInd;
    uint8_t pad[2];
} MWX7925_PACKED;

struct Mwx7925ScanChannel {
    uint8_t band;
    uint8_t channelNum;
} MWX7925_PACKED;

struct Mwx7925ScanChanInfoTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t channelType;
    uint8_t channelsNum;
    uint8_t pad[2];
    struct Mwx7925ScanChannel channels[64];
} MWX7925_PACKED;

struct Mwx7925ScanIeTlv {
    uint16_t tag;
    uint16_t len;
    uint16_t iesLen;
    uint8_t band;
    uint8_t pad;
    uint8_t ies[];
} MWX7925_PACKED;

struct Mwx7925ScanMiscTlv {
    uint16_t tag;
    uint16_t len;
    uint8_t randomMac[6];
    uint8_t rsv[2];
} MWX7925_PACKED;

/* ---- little-endian helpers -------------------------------------------- */
static inline uint16_t
mwx7925GetLe16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
mwx7925GetLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
mwx7925PutLe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
mwx7925PutLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
mwx7925McuZero(uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        p[i] = 0;
}

/* ---- RXD parsing ------------------------------------------------------- */
struct Mwx7925McuRxdInfo {
    uint16_t len;
    uint16_t pktTypeId;
    uint8_t eid;
    uint8_t seq;
    uint8_t option;
    uint8_t extEid;
    uint8_t s2dIndex;
    bool isUnsolicited;
    bool isResult;
};

static inline bool
mwx7925ParseMcuRxd(const uint8_t *buf, uint32_t bufLen,
                   struct Mwx7925McuRxdInfo *out)
{
    if (buf == 0 || out == 0 || bufLen < MWX7925_MCU_RXD_FIXED_SIZE)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->len = mwx7925GetLe16(buf + 32);
    out->pktTypeId = mwx7925GetLe16(buf + 34);
    out->eid = buf[36];
    out->seq = buf[37];
    out->option = buf[38];
    out->extEid = buf[40];
    out->s2dIndex = buf[43];
    out->isUnsolicited =
        (out->option & MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT) != 0;
    out->isResult = out->eid == MWX7925_MCU_UNI_EVENT_RESULT;
    return true;
}

/* ---- TLV iteration ----------------------------------------------------- */
/*
 * TLV convention (Linux add_nested_tlv / OpenBSD mt7925_mcu_hw_scan):
 * the 16-bit len field is the TOTAL TLV size including the 4-byte
 * tag/len header (e.g. UNI_SCAN_REQ len = sizeof(Mwx7925ScanReqTlv) = 20;
 * UNI_SCAN_IE len = sizeof(Mwx7925ScanIeTlv) + iesLen).  A scan
 * command's header tlvNum counts each TLV appended after Mwx7925ScanHdr.
 */
struct Mwx7925TlvView {
    uint16_t tag;
    uint16_t len;       /* total TLV length including 4-byte header */
    const uint8_t *data;
    uint32_t dataLen;
};

/* Returns true and sets *consumed if the TLV at buf is valid. */
static inline bool
mwx7925TlvNext(const uint8_t *buf, uint32_t remaining, uint32_t *consumed,
               struct Mwx7925TlvView *out)
{
    uint16_t tag, len;
    if (buf == 0 || out == 0 || consumed == 0 ||
        remaining < MWX7925_TLV_HDR_BYTES)
        return false;
    tag = mwx7925GetLe16(buf);
    len = mwx7925GetLe16(buf + 2);
    if (len < MWX7925_TLV_HDR_BYTES || (uint32_t)len > remaining)
        return false;
    out->tag = tag;
    out->len = len;
    out->data = buf + MWX7925_TLV_HDR_BYTES;
    out->dataLen = (uint32_t)len - MWX7925_TLV_HDR_BYTES;
    *consumed = len;
    return true;
}

static inline void
mwx7925TlvWriteHdr(uint8_t *dst, uint16_t tag, uint16_t totalLen)
{
    mwx7925PutLe16(dst, tag);
    mwx7925PutLe16(dst + 2, totalLen);
}

/* Parse the 8-byte mt7925_mcu_uni_event payload (cid + status). */
static inline bool
mwx7925ParseUniEvent(const uint8_t *buf, uint32_t len, uint8_t *cid,
                     uint32_t *status)
{
    if (buf == 0 || len < 8u)
        return false;
    if (cid != 0)
        *cid = buf[0];
    if (status != 0)
        *status = mwx7925GetLe32(buf + 4);
    return true;
}

/* ---- MCU TXD builders -------------------------------------------------- */
/*
 * FW_SCATTER is sent raw on the FWDL ring without any MCU TXD header
 * (both Linux mt7925_mcu_fill_message and OpenBSD mwx_mcu_send_mbuf
 * special-case it), so callers must not call these builders for it.
 */
static inline bool
mwx7925McuIsFwScatter(uint32_t cmd)
{
    return (cmd & MWX7925_MCU_CMD_ID_MASK) == MWX7925_MCU_CMD_FW_SCATTER;
}

static inline uint8_t
mwx7925McuUniOption(uint32_t cmd)
{
    uint32_t mcuCmd = cmd & MWX7925_MCU_CMD_ID_MASK;
    uint8_t option = (cmd & MWX7925_MCU_CMD_QUERY_BIT) ?
        MWX7925_MCU_UNI_QUERY_ACK : MWX7925_MCU_UNI_EXT_ACK;

    if (cmd == MWX7925_MCU_UNI_CMD_HIF_CTRL ||
        cmd == MWX7925_MCU_UNI_CMD_CHIP_CONFIG)
        option = (uint8_t)(option & ~MWX7925_MCU_CMD_ACK);
    if (mcuCmd == MWX7925_MCU_UNI_ID_TESTMODE_CTRL ||
        mcuCmd == MWX7925_MCU_UNI_ID_TESTMODE_RX_STAT)
        option = (cmd & MWX7925_MCU_CMD_QUERY_BIT) ? 0x2u : 0x6u;
    return option;
}

/*
 * Build the 48-byte Connac3 UNI command descriptor for a payload of
 * payloadLen bytes. TXD0 TX_BYTES = 48 + payloadLen; txd->len field =
 * payloadLen + 16 (matches Linux skb->len - sizeof(txd[8])).
 */
static inline void
mwx7925McuFillUniTxd(uint8_t *dst, uint32_t cmd, uint16_t payloadLen,
                     uint8_t seq)
{
    uint16_t total = (uint16_t)(MWX7925_MCU_UNI_TXD_SIZE + payloadLen);
    mwx7925McuZero(dst, MWX7925_MCU_UNI_TXD_SIZE);
    mwx7925PutLe32(dst + 0, mwx7925Txd0(total, MWX7925_TX_TYPE_CMD,
                                       MWX7925_TX_MCU_PORT_RX_Q0));
    mwx7925PutLe32(dst + 4,
                   MWX7925_TXD1_HDR_FORMAT(MWX7925_HDR_FMT_CMD));
    mwx7925PutLe16(dst + 32, (uint16_t)(payloadLen + 16u));
    mwx7925PutLe16(dst + 34, (uint16_t)(cmd & MWX7925_MCU_CMD_ID_MASK));
    dst[37] = MWX7925_MCU_PKT_ID;
    dst[39] = seq;
    dst[42] = MWX7925_MCU_S2D_H2N;
    dst[43] = mwx7925McuUniOption(cmd);
}

/*
 * Build the 64-byte Connac3 non-UNI command descriptor.
 * TXD0 TX_BYTES = 64 + payloadLen; txd->len field = payloadLen + 32.
 */
static inline void
mwx7925McuFillTxd(uint8_t *dst, uint32_t cmd, uint16_t payloadLen,
                  uint8_t seq)
{
    uint16_t total = (uint16_t)(MWX7925_MCU_TXD_SIZE + payloadLen);
    uint8_t extCid = (uint8_t)((cmd >> 8) & 0xffu);
    mwx7925McuZero(dst, MWX7925_MCU_TXD_SIZE);
    mwx7925PutLe32(dst + 0, mwx7925Txd0(total, MWX7925_TX_TYPE_CMD,
                                       MWX7925_TX_MCU_PORT_RX_Q0));
    mwx7925PutLe32(dst + 4,
                   MWX7925_TXD1_HDR_FORMAT(MWX7925_HDR_FMT_CMD));
    mwx7925PutLe16(dst + 32, (uint16_t)(payloadLen + 32u));
    mwx7925PutLe16(dst + 34, (uint16_t)MWX7925_MCU_PQ_ID(
        MWX7925_MCU_TX_PORT_IDX_MCU, MWX7925_TX_MCU_PORT_RX_Q0));
    dst[36] = (uint8_t)(cmd & MWX7925_MCU_CMD_ID_MASK);
    dst[37] = MWX7925_MCU_PKT_ID;
    dst[39] = seq;
    dst[40] = 0;
    dst[41] = extCid;
    dst[42] = (cmd & MWX7925_MCU_CMD_WA_BIT) ?
        MWX7925_MCU_S2D_H2C : MWX7925_MCU_S2D_H2N;
    if (extCid != 0 || (cmd & MWX7925_MCU_CMD_CE_BIT) != 0) {
        dst[38] = (cmd & MWX7925_MCU_CMD_QUERY_BIT) ? 0u : 1u;
        dst[43] = extCid ? 1u : 0u;
    } else {
        dst[38] = 3u; /* MCU_Q_NA */
        dst[43] = 0;
    }
}

/* Scan TLV tag values (UNI_SCAN_*) */
#define MWX7925_MCU_UNI_SCAN_REQ             1u
#define MWX7925_MCU_UNI_SCAN_CANCEL          2u
#define MWX7925_MCU_UNI_SCAN_SCHED_REQ       3u
#define MWX7925_MCU_UNI_SCAN_SCHED_ENABLE    4u
#define MWX7925_MCU_UNI_SCAN_SSID            10u
#define MWX7925_MCU_UNI_SCAN_BSSID           11u
#define MWX7925_MCU_UNI_SCAN_CHANNEL         12u
#define MWX7925_MCU_UNI_SCAN_IE              13u
#define MWX7925_MCU_UNI_SCAN_MISC            14u
#define MWX7925_MCU_UNI_SCAN_SSID_MATCH_SETS 15u

/* Scan-done event TLV tags (UNI_EVENT_SCAN_DONE_*) */
#define MWX7925_MCU_UNI_EVENT_SCAN_DONE_BASIC    0u
#define MWX7925_MCU_UNI_EVENT_SCAN_DONE_CHNLINFO 2u
#define MWX7925_MCU_UNI_EVENT_SCAN_DONE_NLO      3u


/* ---- scan function bits (Linux mt76_connac_mcu.h) --------------------- */
#define MWX7925_SCAN_FUNC_RANDOM_MAC    (1u << 0)
#define MWX7925_SCAN_FUNC_RNR_SCAN      (1u << 3)
#define MWX7925_SCAN_FUNC_SPLIT_SCAN    (1u << 5)

#define MWX7925_SCAN_MAX_CHANNELS       64u
#define MWX7925_SCAN_MAX_SSIDS          10u
#define MWX7925_SCAN_MAX_IES            4u
#define MWX7925_SCAN_BASE_PAYLOAD_BYTES 556u /* hdr + 5 mandatory TLVs */

struct Mwx7925ScanSsidArg {
    uint8_t len;        /* 0..32 */
    uint8_t ssid[32];
};

struct Mwx7925ScanIeArg {
    uint8_t band;       /* 0 common, 1 2.4G, 2 5G, 3 6G */
    uint16_t len;       /* > 0 */
    const uint8_t *data;
};

struct Mwx7925ScanReqArgs {
    uint8_t seqNum;     /* bit7 = band_idx (Linux convention) */
    uint8_t bssIdx;
    uint8_t scanType;   /* 0 passive, 1 active */
    uint8_t probeReqNum;
    uint8_t scanFunc;
    uint8_t srcMask;
    uint16_t channelMinDwellTime;
    uint16_t channelDwellTime;
    uint16_t timeoutValue;
    uint16_t probeDelayTime;
    uint32_t funcMaskExt;
    uint8_t ssidType;
    uint8_t ssidsNum;
    struct Mwx7925ScanSsidArg ssids[MWX7925_SCAN_MAX_SSIDS];
    uint8_t bssid[6];
    uint8_t matchCh;
    uint8_t matchSsidInd;
    uint8_t rcpi;
    uint8_t matchShortSsidInd;
    uint8_t channelType;   /* 0 full, 1 2.4G, 2 5G, 3 P2P social, 4 specified */
    uint8_t channelsNum;
    struct Mwx7925ScanChannel channels[MWX7925_SCAN_MAX_CHANNELS];
    uint8_t randomMac[6];
    uint8_t ieCount;
    struct Mwx7925ScanIeArg ies[MWX7925_SCAN_MAX_IES];
};

static inline void
mwx7925McuCopy(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
}

/* Returns the full scan-command payload size, or -1 on invalid args. */
static inline int32_t
mwx7925McuScanReqSize(const struct Mwx7925ScanReqArgs *a)
{
    uint32_t size = MWX7925_SCAN_BASE_PAYLOAD_BYTES;
    uint32_t i;
    if (a == 0)
        return -1;
    if (a->ssidsNum > MWX7925_SCAN_MAX_SSIDS ||
        a->channelsNum > MWX7925_SCAN_MAX_CHANNELS ||
        a->ieCount > MWX7925_SCAN_MAX_IES)
        return -1;
    for (i = 0; i < a->ssidsNum; i++) {
        if (a->ssids[i].len > 32u)
            return -1;
    }
    for (i = 0; i < a->ieCount; i++) {
        if (a->ies[i].len == 0 || a->ies[i].data == 0 ||
            a->ies[i].len > (uint16_t)(0xffffu - 8u))
            return -1;
        size += 8u + (uint32_t)a->ies[i].len;
    }
    if (size > 0xffffu - MWX7925_MCU_UNI_TXD_SIZE)
        return -1;
    return (int32_t)size;
}

/*
 * Build the scan-command payload (Mwx7925ScanHdr + UNI_SCAN_REQ +
 * UNI_SCAN_SSID + UNI_SCAN_BSSID + UNI_SCAN_CHANNEL + UNI_SCAN_MISC +
 * UNI_SCAN_IE*), matching Linux mt7925_mcu_hw_scan and OpenBSD
 * mt7925_mcu_hw_scan.  Returns total payload bytes or -1.
 */
static inline int32_t
mwx7925McuBuildScanReq(uint8_t *dst, uint32_t cap,
                       const struct Mwx7925ScanReqArgs *a)
{
    int32_t sz = mwx7925McuScanReqSize(a);
    uint32_t off = 0, i;
    const uint32_t ssidTlvLen = 4u + 4u + 10u * 36u; /* 368 */
    if (dst == 0 || sz < 0 || (uint32_t)sz > cap)
        return -1;
    mwx7925McuZero(dst, (uint32_t)sz);

    /* scan_hdr: seq_num | band bit, bss_idx, tlv_num (offset 2) */
    dst[0] = a->seqNum;
    dst[1] = a->bssIdx;
    mwx7925PutLe16(dst + 2, (uint16_t)(5u + a->ieCount));
    off = 4;

    /* UNI_SCAN_REQ */
    mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_REQ, 20u);
    dst[off + 4] = a->scanType;
    dst[off + 5] = a->probeReqNum;
    dst[off + 6] = a->scanFunc;
    dst[off + 7] = a->srcMask;
    mwx7925PutLe16(dst + off + 8, a->channelMinDwellTime);
    mwx7925PutLe16(dst + off + 10, a->channelDwellTime);
    mwx7925PutLe16(dst + off + 12, a->timeoutValue);
    mwx7925PutLe16(dst + off + 14, a->probeDelayTime);
    mwx7925PutLe32(dst + off + 16, a->funcMaskExt);
    off += 20u;

    /* UNI_SCAN_SSID */
    mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_SSID,
                       (uint16_t)ssidTlvLen);
    dst[off + 4] = a->ssidType;
    dst[off + 5] = a->ssidsNum;
    for (i = 0; i < a->ssidsNum; i++) {
        uint8_t *slot = dst + off + 8u + i * 36u;
        mwx7925PutLe32(slot, a->ssids[i].len);
        mwx7925McuCopy(slot + 4, a->ssids[i].ssid, a->ssids[i].len);
    }
    off += ssidTlvLen;

    /* UNI_SCAN_BSSID */
    mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_BSSID, 16u);
    mwx7925McuCopy(dst + off + 4, a->bssid, 6);
    dst[off + 10] = a->matchCh;
    dst[off + 11] = a->matchSsidInd;
    dst[off + 12] = a->rcpi;
    dst[off + 13] = a->matchShortSsidInd;
    off += 16u;

    /* UNI_SCAN_CHANNEL */
    mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_CHANNEL, 136u);
    dst[off + 4] = a->channelType;
    dst[off + 5] = a->channelsNum;
    for (i = 0; i < a->channelsNum; i++) {
        dst[off + 8u + i * 2u] = a->channels[i].band;
        dst[off + 9u + i * 2u] = a->channels[i].channelNum;
    }
    off += 136u;

    /* UNI_SCAN_MISC */
    mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_MISC, 12u);
    mwx7925McuCopy(dst + off + 4, a->randomMac, 6);
    off += 12u;

    /* UNI_SCAN_IE */
    for (i = 0; i < a->ieCount; i++) {
        uint16_t tlvLen = (uint16_t)(8u + a->ies[i].len);
        mwx7925TlvWriteHdr(dst + off, MWX7925_MCU_UNI_SCAN_IE, tlvLen);
        mwx7925PutLe16(dst + off + 4, a->ies[i].len);
        dst[off + 6] = a->ies[i].band;
        mwx7925McuCopy(dst + off + 8, a->ies[i].data, a->ies[i].len);
        off += tlvLen;
    }
    return (int32_t)off;
}

/* Build 48-byte UNI TXD + scan payload; returns total bytes or -1. */
static inline int32_t
mwx7925McuBuildScanMsg(uint8_t *dst, uint32_t cap,
                       const struct Mwx7925ScanReqArgs *a, uint8_t seq)
{
    int32_t payload = mwx7925McuScanReqSize(a);
    uint32_t total;
    if (dst == 0 || payload < 0)
        return -1;
    total = MWX7925_MCU_UNI_TXD_SIZE + (uint32_t)payload;
    if (total > cap || total > 0xffffu)
        return -1;
    mwx7925McuFillUniTxd(dst, MWX7925_MCU_UNI_CMD_SCAN_REQ,
                         (uint16_t)payload, seq);
    if (mwx7925McuBuildScanReq(dst + MWX7925_MCU_UNI_TXD_SIZE,
                               cap - MWX7925_MCU_UNI_TXD_SIZE, a) != payload)
        return -1;
    return (int32_t)total;
}

/* ---- scan-done event structures / parser ------------------------------ */
#define MWX7925_MCU_SCAN_CHINFO_NR_MAX 64u

struct Mwx7925McuScanChinfoEvent {
    uint8_t nrChan;
    uint8_t alpha2[3];
} MWX7925_PACKED;

/* Linux struct mt76_connac_hw_scan_done (476 bytes).  OpenBSD's version
 * omits channel_scan_time (348 bytes) and names alpha2 as pad3; fields
 * through beacon_5g_num share identical offsets. */
struct Mwx7925HwScanDone {
    uint8_t seqNum;
    uint8_t sparseChannelNum;
    struct Mwx7925ScanChannel sparseChannel;
    uint8_t completeChannelNum;
    uint8_t currentState;
    uint8_t version;
    uint8_t pad;
    uint32_t beaconScanNum;
    uint8_t pnoEnabled;
    uint8_t pad2[3];
    uint8_t sparseChannelValidNum;
    uint8_t alpha2[3];
    uint8_t channelNum[MWX7925_MCU_SCAN_CHINFO_NR_MAX];
    uint16_t channelIdleTime[MWX7925_MCU_SCAN_CHINFO_NR_MAX];
    uint8_t beaconProbeNum[MWX7925_MCU_SCAN_CHINFO_NR_MAX];
    uint8_t mdrdyCount[MWX7925_MCU_SCAN_CHINFO_NR_MAX];
    uint32_t beacon2gNum;
    uint32_t beacon5gNum;
    uint16_t channelScanTime[MWX7925_MCU_SCAN_CHINFO_NR_MAX];
} MWX7925_PACKED;

#define MWX7925_HW_SCAN_DONE_MIN_BYTES 348u /* through beacon5gNum */

struct Mwx7925ScanDoneInfo {
    bool hasBasic;
    uint8_t seqNum;
    uint8_t sparseChannelNum;
    uint8_t sparseBand;
    uint8_t sparseChannel;
    uint8_t completeChannelNum;
    uint8_t currentState;
    uint8_t version;
    uint32_t beaconScanNum;
    uint32_t beacon2gNum;
    uint32_t beacon5gNum;
    uint32_t basicDataLen;
    bool hasChnlInfo;
    uint8_t nrChan;
    uint8_t alpha2[3];
    bool hasNlo;
    uint8_t tlvCount;
};

/*
 * Parse a complete MCU scan-done event buffer starting at the RXD base
 * (44-byte RXD + 4 skipped bytes = TLV offset 48).  Returns false only
 * when buf is too short to hold the 48-byte prefix.
 */
static inline bool
mwx7925ParseScanDoneEvent(const uint8_t *buf, uint32_t len,
                          struct Mwx7925ScanDoneInfo *out)
{
    uint32_t off;
    if (buf == 0 || out == 0 || len < MWX7925_MCU_SCAN_DONE_TLV_OFFSET)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    off = MWX7925_MCU_SCAN_DONE_TLV_OFFSET;
    while (off < len) {
        struct Mwx7925TlvView v;
        uint32_t used = 0;
        if (!mwx7925TlvNext(buf + off, len - off, &used, &v))
            break;
        out->tlvCount++;
        if (v.tag == MWX7925_MCU_UNI_EVENT_SCAN_DONE_BASIC) {
            if (v.dataLen >= MWX7925_HW_SCAN_DONE_MIN_BYTES) {
                const uint8_t *d = v.data;
                out->hasBasic = true;
                out->seqNum = d[0];
                out->sparseChannelNum = d[1];
                out->sparseBand = d[2];
                out->sparseChannel = d[3];
                out->completeChannelNum = d[4];
                out->currentState = d[5];
                out->version = d[6];
                out->beaconScanNum = mwx7925GetLe32(
                    d + offsetof(struct Mwx7925HwScanDone, beaconScanNum));
                out->beacon2gNum = mwx7925GetLe32(
                    d + offsetof(struct Mwx7925HwScanDone, beacon2gNum));
                out->beacon5gNum = mwx7925GetLe32(
                    d + offsetof(struct Mwx7925HwScanDone, beacon5gNum));
                out->basicDataLen = v.dataLen;
            }
        } else if (v.tag == MWX7925_MCU_UNI_EVENT_SCAN_DONE_CHNLINFO) {
            if (v.dataLen >= sizeof(struct Mwx7925McuScanChinfoEvent)) {
                out->hasChnlInfo = true;
                out->nrChan = v.data[0];
                out->alpha2[0] = v.data[1];
                out->alpha2[1] = v.data[2];
                out->alpha2[2] = v.data[3];
            }
        } else if (v.tag == MWX7925_MCU_UNI_EVENT_SCAN_DONE_NLO) {
            out->hasNlo = true;
        }
        off += used;
    }
    return true;
}


/* ---- P10-4x: unsolicited HIF_CTRL event (MCU_UNI_EVENT_HIF_CTRL=0x03) ----
 * Linux mt7925_mcu_uni_hif_ctrl_event / mt7925_mcu_handle_hif_ctrl_basic:
 * TLVs start at RXD+4 (offset 48), tag 0 = UNI_EVENT_HIF_CTRL_BASIC with
 * data[0]=cid, data[4..7]=status, data[8]=hif_type,
 * data[9]=hif_tx_traffic_status, data[10]=hif_rx_traffic_status,
 * data[11]=hifsuspend.  hifsuspend=1 -> hif_idle, 0 -> hif_resumed. */
#define MWX7925_MCU_UNI_EVENT_HIF_CTRL        0x03u
#define MWX7925_MCU_HIF_CTRL_TLV_OFFSET       48u
#define MWX7925_MCU_HIF_CTRL_BASIC_MIN_BYTES  16u
#define MWX7925_MCU_HIF_CTRL_TAG_BASIC        0u

struct Mwx7925HifCtrlEvent {
    bool found;
    uint8_t cid;
    uint32_t status;
    uint8_t hifType;
    uint8_t txStatus;
    uint8_t rxStatus;
    uint8_t suspend;
};

static inline bool
mwx7925ParseHifCtrlEvent(const uint8_t *buf, uint32_t len,
                         struct Mwx7925HifCtrlEvent *out)
{
    uint32_t off;

    if (out != 0)
        mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    if (buf == 0 || out == 0 || len < MWX7925_MCU_HIF_CTRL_TLV_OFFSET)
        return false;
    off = MWX7925_MCU_HIF_CTRL_TLV_OFFSET;
    while (off < len) {
        struct Mwx7925TlvView v;
        uint32_t used = 0;
        if (!mwx7925TlvNext(buf + off, len - off, &used, &v))
            break;
        if (v.tag == MWX7925_MCU_HIF_CTRL_TAG_BASIC &&
            v.dataLen >= MWX7925_MCU_HIF_CTRL_BASIC_MIN_BYTES) {
            const uint8_t *d = v.data;
            out->found = true;
            out->cid = d[0];
            out->status = mwx7925GetLe32(d + 4);
            out->hifType = d[8];
            out->txStatus = d[9];
            out->rxStatus = d[10];
            out->suspend = d[11];
            return true;
        }
        off += used;
    }
    return false;
}

#endif /* Mwx7925Mcu_h */
