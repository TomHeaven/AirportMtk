/*
 * Mwx7925Txs.h — P10 Connac3 (MT7925) TX status (TXS) parsing helpers.
 *
 * Field definitions from Linux mt76_connac3_mac.h (MT_TXS0..7, MPDU/PPDU
 * TXS5..7) and mt7925_mac.c (mt7925_mac_add_txs / mt7925_rx_check).
 *
 * TXS event records have two layouts in Linux (both call
 * mt7925_mac_add_txs(), which decodes only the first 8 dwords TXS0..7):
 *   - data/PCIe RX ring path (mt7925_rx_check): 4-DW header, 12-DW (48 B)
 *     record stride; dwords 8..11 unused;
 *   - MCU/skb path (mt7925_queue_rx_skb): 2-DW header, 8-DW (32 B) stride.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Txs_h
#define Mwx7925Txs_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

#define MWX7925_TXS_HDR_DWORDS          4u
#define MWX7925_TXS_RECORD_DWORDS       12u
#define MWX7925_TXS_RECORD_BYTES        48u
#define MWX7925_TXS_USED_DWORDS         8u
#define MWX7925_TXS_USED_BYTES          32u
#define MWX7925_TXS_MCU_HDR_DWORDS      2u
#define MWX7925_TXS_MCU_RECORD_DWORDS   8u
#define MWX7925_TXS_MCU_RECORD_BYTES    32u

/* TXS1 */
#define MWX7925_TXS1_SEQNO_MASK         0xfff00000u
#define MWX7925_TXS1_SEQNO_SHIFT        20
#define MWX7925_TXS1_RESP_RATE_MASK     0x000f0000u
#define MWX7925_TXS1_RESP_RATE_SHIFT    16
#define MWX7925_TXS1_RXV_SEQNO_MASK     0x0000ff00u
#define MWX7925_TXS1_RXV_SEQNO_SHIFT    8
#define MWX7925_TXS1_TX_POWER_DBM_MASK  0x000000ffu

/* TXS2 */
#define MWX7925_TXS2_BF_STATUS_MASK     0xc0000000u
#define MWX7925_TXS2_BF_STATUS_SHIFT    30
#define MWX7925_TXS2_BAND_MASK          0x30000000u
#define MWX7925_TXS2_BAND_SHIFT         28
#define MWX7925_TXS2_WCID_MASK          0x0fff0000u
#define MWX7925_TXS2_WCID_SHIFT         16
#define MWX7925_TXS2_TX_DELAY_MASK      0x0000ffffu

/* TXS3 */
#define MWX7925_TXS3_PID_MASK           0xff000000u
#define MWX7925_TXS3_PID_SHIFT          24
#define MWX7925_TXS3_RATE_STBC          (1u << 7)
#define MWX7925_TXS3_FIXED_RATE         (1u << 6)
#define MWX7925_TXS3_SRC_MASK           0x00000030u
#define MWX7925_TXS3_SRC_SHIFT          4
#define MWX7925_TXS3_SHARED_ANTENNA     (1u << 3)
#define MWX7925_TXS3_LAST_TX_RATE_MASK  0x00000007u

/* TXS4 */
#define MWX7925_TXS4_TIMESTAMP_MASK     0xffffffffu

/* MPDU-based TXS5..7 */
#define MWX7925_TXS5_F0_FINAL_MPDU      (1u << 31)
#define MWX7925_TXS5_F0_QOS             (1u << 30)
#define MWX7925_TXS5_F0_TX_COUNT_MASK   0x3e000000u
#define MWX7925_TXS5_F0_TX_COUNT_SHIFT  25
#define MWX7925_TXS5_F0_FRONT_TIME_MASK 0x01ffffffu
#define MWX7925_TXS5_F1_MPDU_TX_COUNT_MASK 0xff000000u
#define MWX7925_TXS5_F1_MPDU_TX_COUNT_SHIFT 24
#define MWX7925_TXS5_F1_MPDU_TX_BYTES_MASK 0x00ffffffu

#define MWX7925_TXS6_F0_NOISE_3_SHIFT   24
#define MWX7925_TXS6_F0_NOISE_2_SHIFT   16
#define MWX7925_TXS6_F0_NOISE_1_SHIFT   8
#define MWX7925_TXS6_F0_NOISE_0_SHIFT   0
#define MWX7925_TXS6_F1_MPDU_FAIL_COUNT_MASK 0xff000000u
#define MWX7925_TXS6_F1_MPDU_FAIL_COUNT_SHIFT 24
#define MWX7925_TXS6_F1_MPDU_FAIL_BYTES_MASK 0x00ffffffu

#define MWX7925_TXS7_F0_RCPI_3_SHIFT    24
#define MWX7925_TXS7_F0_RCPI_2_SHIFT    16
#define MWX7925_TXS7_F0_RCPI_1_SHIFT    8
#define MWX7925_TXS7_F0_RCPI_0_SHIFT    0
#define MWX7925_TXS7_F1_MPDU_RETRY_COUNT_MASK 0xff000000u
#define MWX7925_TXS7_F1_MPDU_RETRY_COUNT_SHIFT 24
#define MWX7925_TXS7_F1_MPDU_RETRY_BYTES_MASK 0x00ffffffu

/* PPDU-based TXS5..7 */
#define MWX7925_TXS5_MPDU_TX_CNT_MASK   0x7ff00000u
#define MWX7925_TXS5_MPDU_TX_CNT_SHIFT  20
#define MWX7925_TXS5_MPDU_TX_BYTE_SCALE (1u << 15)
#define MWX7925_TXS5_MPDU_TX_BYTE_MASK  0x00007fffu
#define MWX7925_TXS6_MPDU_FAIL_CNT_MASK 0x7ff00000u
#define MWX7925_TXS6_MPDU_FAIL_CNT_SHIFT 20
#define MWX7925_TXS6_MPDU_FAIL_BYTE_SCALE (1u << 15)
#define MWX7925_TXS6_MPDU_FAIL_BYTE_MASK 0x00007fffu
#define MWX7925_TXS7_MPDU_RETRY_CNT_MASK 0x7ff00000u
#define MWX7925_TXS7_MPDU_RETRY_CNT_SHIFT 20
#define MWX7925_TXS7_MPDU_RETRY_BYTE_SCALE (1u << 15)
#define MWX7925_TXS7_MPDU_RETRY_BYTE_MASK 0x00007fffu

#define MWX7925_TXS0_ACK_ERROR_MASK     0x00070000u /* queue|rts|ack timeout */

struct Mwx7925TxsInfo {
    uint32_t raw[MWX7925_TXS_USED_DWORDS];
    uint8_t bw;
    uint8_t tid;
    uint8_t ampdu;
    uint8_t format;
    uint8_t baError;
    uint8_t psFlag;
    uint8_t txopTimeout;
    uint8_t bipError;
    uint8_t queueTimeout;
    uint8_t rtsTimeout;
    uint8_t ackTimeout;
    uint8_t statusHost;
    uint8_t statusMcu;
    uint8_t ackError;
    uint16_t txRate;
    uint16_t seqNo;
    uint8_t respRate;
    uint8_t rxvSeqNo;
    uint8_t txPowerDbm;
    uint8_t bfStatus;
    uint8_t band;
    uint16_t wcid;
    uint16_t txDelay;
    uint8_t pid;
    uint8_t rateStbc;
    uint8_t fixedRate;
    uint8_t src;
    uint8_t sharedAntenna;
    uint8_t lastTxRate;
    uint32_t timestamp;
    uint32_t txs5;
    uint32_t txs6;
    uint32_t txs7;
};

/* Linux mt76_connac2_mac_fill_txs(): format > 1 means PPDU based. */
static inline bool
mwx7925TxsFormatIsPpdu(uint8_t format)
{
    return format > 1u;
}

static inline bool
mwx7925TxsHasAckError(uint32_t txs0)
{
    return (txs0 & MWX7925_TXS0_ACK_ERROR_MASK) != 0;
}

/*
 * Parse one TXS record (first 8 dwords TXS0..7 decoded).  Accepts either a
 * 32-byte MCU record or a 48-byte data-ring record (minimum 32 bytes).
 * Returns false if len < 32 or pointers are null.
 */
static inline bool
mwx7925ParseTxs(const uint8_t *buf, uint32_t len,
                struct Mwx7925TxsInfo *out)
{
    uint32_t i, t0, t1, t2, t3;
    if (buf == 0 || out == 0 || len < MWX7925_TXS_USED_BYTES)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    for (i = 0; i < MWX7925_TXS_USED_DWORDS; i++)
        out->raw[i] = mwx7925GetLe32(buf + i * 4u);
    t0 = out->raw[0];
    t1 = out->raw[1];
    t2 = out->raw[2];
    t3 = out->raw[3];

    out->bw = (uint8_t)((t0 >> 29) & 0x7u);
    out->tid = (uint8_t)((t0 >> 26) & 0x7u);
    out->ampdu = (uint8_t)((t0 >> 25) & 1u);
    out->format = (uint8_t)((t0 >> 23) & 0x3u);
    out->baError = (uint8_t)((t0 >> 22) & 1u);
    out->psFlag = (uint8_t)((t0 >> 21) & 1u);
    out->txopTimeout = (uint8_t)((t0 >> 20) & 1u);
    out->bipError = (uint8_t)((t0 >> 19) & 1u);
    out->queueTimeout = (uint8_t)((t0 >> 18) & 1u);
    out->rtsTimeout = (uint8_t)((t0 >> 17) & 1u);
    out->ackTimeout = (uint8_t)((t0 >> 16) & 1u);
    out->statusHost = (uint8_t)((t0 >> 15) & 1u);
    out->statusMcu = (uint8_t)((t0 >> 14) & 1u);
    out->ackError = mwx7925TxsHasAckError(t0) ? 1u : 0u;
    out->txRate = (uint16_t)(t0 & 0x3fffu);

    out->seqNo = (uint16_t)((t1 >> 20) & 0xfffu);
    out->respRate = (uint8_t)((t1 >> 16) & 0xfu);
    out->rxvSeqNo = (uint8_t)((t1 >> 8) & 0xffu);
    out->txPowerDbm = (uint8_t)(t1 & 0xffu);

    out->bfStatus = (uint8_t)((t2 >> 30) & 0x3u);
    out->band = (uint8_t)((t2 >> 28) & 0x3u);
    out->wcid = (uint16_t)((t2 >> 16) & 0xfffu);
    out->txDelay = (uint16_t)(t2 & 0xffffu);

    out->pid = (uint8_t)((t3 >> 24) & 0xffu);
    out->rateStbc = (uint8_t)((t3 >> 7) & 1u);
    out->fixedRate = (uint8_t)((t3 >> 6) & 1u);
    out->src = (uint8_t)((t3 >> 4) & 0x3u);
    out->sharedAntenna = (uint8_t)((t3 >> 3) & 1u);
    out->lastTxRate = (uint8_t)(t3 & 0x7u);

    out->timestamp = out->raw[4];
    out->txs5 = out->raw[5];
    out->txs6 = out->raw[6];
    out->txs7 = out->raw[7];
    return true;
}

/* ---- MPDU-based TXS5..7 decoders --------------------------------------- */
struct Mwx7925TxsMpduF0 {
    uint8_t finalMpdu;
    uint8_t qos;
    uint8_t txCount;
    uint32_t frontTime;
    uint8_t noise[4];   /* noise0..3 */
    uint8_t rcpi[4];    /* rcpi0..3 */
};

static inline void
mwx7925TxsDecodeMpduF0(uint32_t txs5, uint32_t txs6, uint32_t txs7,
                       struct Mwx7925TxsMpduF0 *out)
{
    if (out == 0)
        return;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->finalMpdu = (uint8_t)((txs5 >> 31) & 1u);
    out->qos = (uint8_t)((txs5 >> 30) & 1u);
    out->txCount = (uint8_t)((txs5 >> 25) & 0x1fu);
    out->frontTime = txs5 & 0x01ffffffu;
    out->noise[0] = (uint8_t)(txs6 & 0xffu);
    out->noise[1] = (uint8_t)((txs6 >> 8) & 0xffu);
    out->noise[2] = (uint8_t)((txs6 >> 16) & 0xffu);
    out->noise[3] = (uint8_t)((txs6 >> 24) & 0xffu);
    out->rcpi[0] = (uint8_t)(txs7 & 0xffu);
    out->rcpi[1] = (uint8_t)((txs7 >> 8) & 0xffu);
    out->rcpi[2] = (uint8_t)((txs7 >> 16) & 0xffu);
    out->rcpi[3] = (uint8_t)((txs7 >> 24) & 0xffu);
}

struct Mwx7925TxsMpduF1 {
    uint8_t txCount;
    uint32_t txBytes;
    uint8_t failCount;
    uint32_t failBytes;
    uint8_t retryCount;
    uint32_t retryBytes;
};

static inline void
mwx7925TxsDecodeMpduF1(uint32_t txs5, uint32_t txs6, uint32_t txs7,
                       struct Mwx7925TxsMpduF1 *out)
{
    if (out == 0)
        return;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->txCount = (uint8_t)((txs5 >> 24) & 0xffu);
    out->txBytes = txs5 & 0x00ffffffu;
    out->failCount = (uint8_t)((txs6 >> 24) & 0xffu);
    out->failBytes = txs6 & 0x00ffffffu;
    out->retryCount = (uint8_t)((txs7 >> 24) & 0xffu);
    out->retryBytes = txs7 & 0x00ffffffu;
}

/* ---- PPDU-based TXS5..7 decoder ---------------------------------------- */
struct Mwx7925TxsPpduStats {
    uint16_t txCount;
    uint8_t txByteScale;
    uint16_t txBytes;
    uint16_t failCount;
    uint8_t failByteScale;
    uint16_t failBytes;
    uint16_t retryCount;
    uint8_t retryByteScale;
    uint16_t retryBytes;
};

static inline void
mwx7925TxsDecodePpdu(uint32_t txs5, uint32_t txs6, uint32_t txs7,
                     struct Mwx7925TxsPpduStats *out)
{
    if (out == 0)
        return;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    out->txCount = (uint16_t)((txs5 >> 20) & 0x7ffu);
    out->txByteScale = (uint8_t)((txs5 >> 15) & 1u);
    out->txBytes = (uint16_t)(txs5 & 0x7fffu);
    out->failCount = (uint16_t)((txs6 >> 20) & 0x7ffu);
    out->failByteScale = (uint8_t)((txs6 >> 15) & 1u);
    out->failBytes = (uint16_t)(txs6 & 0x7fffu);
    out->retryCount = (uint16_t)((txs7 >> 20) & 0x7ffu);
    out->retryByteScale = (uint8_t)((txs7 >> 15) & 1u);
    out->retryBytes = (uint16_t)(txs7 & 0x7fffu);
}

#endif /* Mwx7925Txs_h */
