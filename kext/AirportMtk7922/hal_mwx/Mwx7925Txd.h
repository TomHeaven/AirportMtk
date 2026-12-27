/*
 * Mwx7925Txd.h — P10 Connac3 (MT7925) TX/MSDU descriptor helpers.
 *
 * Field definitions cross-checked against Linux
 * drivers/net/wireless/mediatek/mt76/mt76_connac3_mac.h (MT_TXD0..7/9,
 * MT_TXP*, MT_TX_RATE*, MT_TXFREE0/1, MT_TXS*) and OpenBSD
 * sys/dev/pci/if_mwxreg.h MT7925_TXD*.
 *
 * Note: OpenBSD MT7925_TXD1_TGID_MASK is 0x00030000, which overlaps
 * MT7925_TXD1_TID_MASK/HDR_INFO; Linux defines MT_TXD1_TGID GENMASK(13,12)
 * (mask 0x3000).  This header follows Linux.  MT_TXD1_BIP and
 * MT_TXD1_HDR_INFO/MT_TXD1_ETH_802_3 intentionally overlap at bits 24/20
 * in Linux itself (mode-dependent overlay).
 */
#ifndef Mwx7925Txd_h
#define Mwx7925Txd_h

#include <stdint.h>
#include <stdbool.h>

#define MWX7925_TXD_SIZE_DW             8u      /* MT_TXD_SIZE = 8 dwords */
#define MWX7925_TXD_SIZE_BYTES          32u

/* TXD0 */
#define MWX7925_TXD0_Q_IDX_MASK         0xfe000000u
#define MWX7925_TXD0_Q_IDX_SHIFT        25
#define MWX7925_TXD0_PKT_FMT_MASK       0x01800000u
#define MWX7925_TXD0_PKT_FMT_SHIFT      23
#define MWX7925_TXD0_ETH_TYPE_OFFSET_MASK 0x007f0000u
#define MWX7925_TXD0_ETH_TYPE_OFFSET_SHIFT 16
#define MWX7925_TXD0_TX_BYTES_MASK      0x0000ffffu

/* TXD1 */
#define MWX7925_TXD1_FIXED_RATE         (1u << 31)
#define MWX7925_TXD1_OWN_MAC_MASK       0x7e000000u
#define MWX7925_TXD1_OWN_MAC_SHIFT      25
#define MWX7925_TXD1_TID_MASK           0x01e00000u
#define MWX7925_TXD1_TID_SHIFT          21
#define MWX7925_TXD1_BIP                (1u << 24)
#define MWX7925_TXD1_ETH_802_3          (1u << 20)
#define MWX7925_TXD1_HDR_INFO_MASK      0x001f0000u
#define MWX7925_TXD1_HDR_INFO_SHIFT     16
#define MWX7925_TXD1_HDR_FORMAT_MASK    0x0000c000u
#define MWX7925_TXD1_HDR_FORMAT_SHIFT   14
#define MWX7925_TXD1_TGID_MASK          0x00003000u  /* Linux GENMASK(13,12) */
#define MWX7925_TXD1_TGID_SHIFT         12
#define MWX7925_TXD1_WLAN_IDX_MASK      0x00000fffu

#define MWX7925_TXD1_HDR_FORMAT(f)      (((uint32_t)(f) & 0x3u) << 14)
#define MWX7925_HDR_FMT_802_3           0u
#define MWX7925_HDR_FMT_CMD             1u
#define MWX7925_HDR_FMT_802_11          2u
#define MWX7925_HDR_FMT_802_11_EXT      3u

#define MWX7925_TX_TYPE_CT              0u      /* TXD0_PKT_FMT */
#define MWX7925_TX_TYPE_SF              1u
#define MWX7925_TX_TYPE_CMD             2u
#define MWX7925_TX_TYPE_FW              3u

/* Queue indices (MT_LMAC_* and MT_TX_MCU_PORT_*) */
#define MWX7925_LMAC_AC0                0x0u
#define MWX7925_LMAC_ALTX0              0x10u
#define MWX7925_LMAC_BMC0               0x11u
#define MWX7925_LMAC_BCN0               0x12u
#define MWX7925_LMAC_PSMP0              0x13u
#define MWX7925_TX_MCU_PORT_RX_Q0       0x20u
#define MWX7925_TX_MCU_PORT_RX_FWDL     0x3eu

/* TXD2 */
#define MWX7925_TXD2_POWER_OFFSET_MASK  0xfc000000u
#define MWX7925_TXD2_POWER_OFFSET_SHIFT 26
#define MWX7925_TXD2_MAX_TX_TIME_MASK   0x03ff0000u
#define MWX7925_TXD2_MAX_TX_TIME_SHIFT  16
#define MWX7925_TXD2_FRAG_MASK          0x0000c000u
#define MWX7925_TXD2_FRAG_SHIFT         14
#define MWX7925_TXD2_HTC_VLD            (1u << 13)
#define MWX7925_TXD2_DURATION           (1u << 12)
#define MWX7925_TXD2_HDR_PAD_MASK       0x00000c00u
#define MWX7925_TXD2_HDR_PAD_SHIFT      10
#define MWX7925_TXD2_RTS                (1u << 9)
#define MWX7925_TXD2_OWN_MAC_MAP        (1u << 8)
#define MWX7925_TXD2_OWN_MAC_MAP_V2     (1u << 9)   /* overlaps RTS */
#define MWX7925_TXD2_BF_TYPE_MASK       0x000000c0u /* Linux GENMASK(6,7) -> bits 7:6 */
#define MWX7925_TXD2_BF_TYPE_V2_MASK    0x000001c0u /* GENMASK(6,8) -> bits 8:6 */
#define MWX7925_TXD2_FRAME_TYPE_MASK    0x00000030u
#define MWX7925_TXD2_FRAME_TYPE_SHIFT   4
#define MWX7925_TXD2_SUB_TYPE_MASK      0x0000000fu

/* TXD3 */
#define MWX7925_TXD3_SN_VALID           (1u << 31)
#define MWX7925_TXD3_PN_VALID           (1u << 30)
#define MWX7925_TXD3_SW_POWER_MGMT      (1u << 29)
#define MWX7925_TXD3_BA_DISABLE         (1u << 28)
#define MWX7925_TXD3_SEQ_MASK           0x0fff0000u
#define MWX7925_TXD3_SEQ_SHIFT          16
#define MWX7925_TXD3_REM_TX_COUNT_MASK  0x0000f800u
#define MWX7925_TXD3_REM_TX_COUNT_SHIFT 11
#define MWX7925_TXD3_TX_COUNT_MASK      0x000007c0u
#define MWX7925_TXD3_TX_COUNT_SHIFT     6
#define MWX7925_TXD3_HW_AMSDU           (1u << 5)
#define MWX7925_TXD3_BCM                (1u << 4)
#define MWX7925_TXD3_EEOSP              (1u << 3)
#define MWX7925_TXD3_EMRD               (1u << 2)
#define MWX7925_TXD3_PROTECT_FRAME      (1u << 1)
#define MWX7925_TXD3_NO_ACK             (1u << 0)

/* TXD4/5 */
#define MWX7925_TXD4_PN_LOW_MASK        0xffffffffu
#define MWX7925_TXD5_PN_HIGH_MASK       0xffff0000u
#define MWX7925_TXD5_PN_HIGH_SHIFT      16
#define MWX7925_TXD5_FL                 (1u << 15)
#define MWX7925_TXD5_BYPASS_TBB         (1u << 14)
#define MWX7925_TXD5_BYPASS_RBB         (1u << 13)
#define MWX7925_TXD5_BSS_COLOR_ZERO     (1u << 12)
#define MWX7925_TXD5_OCUP_BY_OTHER_LNK  (1u << 11)
#define MWX7925_TXD5_TX_STATUS_HOST     (1u << 10)
#define MWX7925_TXD5_TX_STATUS_MCU      (1u << 9)
#define MWX7925_TXD5_TX_STATUS_FMT      (1u << 8)
#define MWX7925_TXD5_PID_MASK           0x000000ffu

/* TXD6 */
#define MWX7925_TXD6_TX_SRC_MASK        0xc0000000u
#define MWX7925_TXD6_TX_SRC_SHIFT       30
#define MWX7925_TXD6_VTA                (1u << 28)
#define MWX7925_TXD6_FIXED_BW           (1u << 25)
#define MWX7925_TXD6_BW_MASK            0x01c00000u  /* GENMASK(24,22) */
#define MWX7925_TXD6_BW_SHIFT           22
#define MWX7925_TXD6_BW_V2_MASK         0x03c00000u  /* GENMASK(25,22) */
#define MWX7925_TXD6_TX_RATE_MASK       0x003f0000u  /* GENMASK(21,16) */
#define MWX7925_TXD6_TX_RATE_SHIFT      16
#define MWX7925_TXD6_TIMESTAMP_OFS_EN   (1u << 15)
#define MWX7925_TXD6_TIMESTAMP_OFS_EN_V2_MASK 0x0000e000u /* bits 15:13 */
#define MWX7925_TXD6_TIMESTAMP_OFS_IDX_MASK   0x00007c00u /* bits 14:10 */
#define MWX7925_TXD6_TIMESTAMP_OFS_IDX_V2_MASK 0x00001f00u /* bits 12:8 */
#define MWX7925_TXD6_TID_ADDBA_MASK     0x00000700u
#define MWX7925_TXD6_TID_ADDBA_SHIFT    8
#define MWX7925_TXD6_MSDU_CNT_MASK      0x000003f0u
#define MWX7925_TXD6_MSDU_CNT_SHIFT     4
#define MWX7925_TXD6_MSDU_CNT_V2_MASK   0x0000fc00u
#define MWX7925_TXD6_MSDU_CNT_V2_SHIFT  10
#define MWX7925_TXD6_DIS_MAT            (1u << 3)
#define MWX7925_TXD6_DAS                (1u << 2)
#define MWX7925_TXD6_AMSDU_CAP          (1u << 1)
#define MWX7925_TXD6_MLD                (1u << 0)

/* TXD7 */
#define MWX7925_TXD7_TXD_LEN_MASK       0xc0000000u
#define MWX7925_TXD7_TXD_LEN_SHIFT      30
#define MWX7925_TXD7_IP_SUM             (1u << 29)
#define MWX7925_TXD7_DROP_BY_SDO        (1u << 28)
#define MWX7925_TXD7_MAC_TXD            (1u << 27)
#define MWX7925_TXD7_CTXD               (1u << 26)
#define MWX7925_TXD7_CTXD_CNT_MASK      0x03c00000u
#define MWX7925_TXD7_CTXD_CNT_SHIFT     22
#define MWX7925_TXD7_UDP_TCP_SUM        (1u << 15)
#define MWX7925_TXD7_IMMEDIATE_TX       (1u << 14)
#define MWX7925_TXD7_FORCE_RTS_CTS      (1u << 13)
#define MWX7925_TXD7_ENABLE_ICI         (1u << 12)
#define MWX7925_TXD7_TX_TIME_MASK       0x000003ffu

#define MWX7925_TXD9_WLAN_IDX_MASK      0x00ffff00u  /* GENMASK(23,8) */
#define MWX7925_TXD9_WLAN_IDX_SHIFT     8

/* TXP (TX packet descriptor) */
#define MWX7925_TXP_BUF_LEN_MASK        0x00000fffu
#define MWX7925_TXP_DMA_ADDR_H_MASK     0x0000f000u
#define MWX7925_TXP_DMA_ADDR_H_SHIFT    12
#define MWX7925_TXP0_TOKEN_ID0_MASK     0x00007fffu
#define MWX7925_TXP0_TOKEN_ID0_VALID    (1u << 15)
#define MWX7925_TXP1_TID_ADDBA_MASK     0x00007000u
#define MWX7925_TXP1_TID_ADDBA_SHIFT    12
#define MWX7925_TXP3_ML0_MASK           (1u << 15)
#define MWX7925_TXP3_DMA_ADDR_H_MASK    0x00003000u
#define MWX7925_TXP3_DMA_ADDR_H_SHIFT   12

/* TX rate word (MT_TX_RATE_*) */
#define MWX7925_TX_RATE_STBC            (1u << 14)
#define MWX7925_TX_RATE_NSS_MASK        0x00003c00u
#define MWX7925_TX_RATE_NSS_SHIFT       10
#define MWX7925_TX_RATE_MODE_MASK       0x000003c0u
#define MWX7925_TX_RATE_MODE_SHIFT      6
#define MWX7925_TX_RATE_SU_EXT_TONE     (1u << 5)
#define MWX7925_TX_RATE_DCM            (1u << 4)
#define MWX7925_TX_RATE_IDX_MASK        0x0000003fu

/* TXFREE0/1 header (MT_TXFREE0_* and MT_TXFREE1_*) */
#define MWX7925_TXFREE0_PKT_TYPE_MASK   0xf8000000u
#define MWX7925_TXFREE0_PKT_TYPE_SHIFT  27
#define MWX7925_TXFREE0_MSDU_CNT_MASK   0x03ff0000u
#define MWX7925_TXFREE0_MSDU_CNT_SHIFT  16
#define MWX7925_TXFREE0_RX_BYTE_MASK    0x0000ffffu
#define MWX7925_TXFREE1_VER_MASK        0x000f0000u
#define MWX7925_TXFREE1_VER_SHIFT       16

/* TXS (unit: dwords; MT_TXS_HDR_SIZE + MT_TXS_SIZE) */
#define MWX7925_TXS_HDR_SIZE_DW         4u
#define MWX7925_TXS_SIZE_DW             12u
#define MWX7925_TXS0_BW_MASK            0xe0000000u
#define MWX7925_TXS0_BW_SHIFT           29
#define MWX7925_TXS0_TID_MASK           0x1c000000u
#define MWX7925_TXS0_TID_SHIFT          26
#define MWX7925_TXS0_AMPDU              (1u << 25)
#define MWX7925_TXS0_TXS_FORMAT_MASK    0x01800000u
#define MWX7925_TXS0_TXS_FORMAT_SHIFT   23
#define MWX7925_TXS0_BA_ERROR           (1u << 22)
#define MWX7925_TXS0_PS_FLAG            (1u << 21)
#define MWX7925_TXS0_TXOP_TIMEOUT       (1u << 20)
#define MWX7925_TXS0_BIP_ERROR          (1u << 19)
#define MWX7925_TXS0_QUEUE_TIMEOUT      (1u << 18)
#define MWX7925_TXS0_RTS_TIMEOUT        (1u << 17)
#define MWX7925_TXS0_ACK_TIMEOUT        (1u << 16)
#define MWX7925_TXS0_TX_STATUS_HOST     (1u << 15)
#define MWX7925_TXS0_TX_STATUS_MCU      (1u << 14)
#define MWX7925_TXS0_TX_RATE_MASK       0x00003fffu

/* Pure builders (bit-exact with Linux field layout). */
static inline uint32_t
mwx7925Txd0(uint16_t txBytes, uint8_t pktFmt, uint8_t qIdx)
{
    return (((uint32_t)qIdx & 0x7fu) << MWX7925_TXD0_Q_IDX_SHIFT) |
           (((uint32_t)pktFmt & 0x3u) << MWX7925_TXD0_PKT_FMT_SHIFT) |
           ((uint32_t)txBytes & MWX7925_TXD0_TX_BYTES_MASK);
}

static inline uint32_t
mwx7925Txd1(uint16_t wlanIdx, uint8_t ownMac, uint8_t hdrFormat,
            uint8_t hdrInfoHalfwords, uint8_t tid, uint8_t tgid,
            bool fixedRate, bool eth8023, bool bip)
{
    uint32_t v;
    v = ((uint32_t)wlanIdx & MWX7925_TXD1_WLAN_IDX_MASK) |
        (((uint32_t)ownMac & 0x3fu) << MWX7925_TXD1_OWN_MAC_SHIFT) |
        (((uint32_t)hdrFormat & 0x3u) << MWX7925_TXD1_HDR_FORMAT_SHIFT) |
        (((uint32_t)hdrInfoHalfwords & 0x1fu) << MWX7925_TXD1_HDR_INFO_SHIFT) |
        (((uint32_t)tid & 0xfu) << MWX7925_TXD1_TID_SHIFT) |
        (((uint32_t)tgid & 0x3u) << MWX7925_TXD1_TGID_SHIFT);
    if (fixedRate)
        v |= MWX7925_TXD1_FIXED_RATE;
    if (eth8023)
        v |= MWX7925_TXD1_ETH_802_3;
    if (bip)
        v |= MWX7925_TXD1_BIP;
    return v;
}

static inline uint32_t
mwx7925Txd2(uint8_t frameType, uint8_t subType)
{
    return (((uint32_t)frameType & 0x3u) << MWX7925_TXD2_FRAME_TYPE_SHIFT) |
           ((uint32_t)subType & MWX7925_TXD2_SUB_TYPE_MASK);
}

static inline uint32_t
mwx7925Txd3(uint16_t seq, uint8_t remTxCount, uint8_t txCount,
            bool hwAmsdu, bool bcm, bool protectFrame, bool noAck,
            bool baDisable)
{
    uint32_t v;
    v = (((uint32_t)seq & 0x0fffu) << MWX7925_TXD3_SEQ_SHIFT) |
        (((uint32_t)remTxCount & 0x1fu) << MWX7925_TXD3_REM_TX_COUNT_SHIFT) |
        (((uint32_t)txCount & 0x1fu) << MWX7925_TXD3_TX_COUNT_SHIFT);
    if (hwAmsdu)
        v |= MWX7925_TXD3_HW_AMSDU;
    if (bcm)
        v |= MWX7925_TXD3_BCM;
    if (protectFrame)
        v |= MWX7925_TXD3_PROTECT_FRAME;
    if (noAck)
        v |= MWX7925_TXD3_NO_ACK;
    if (baDisable)
        v |= MWX7925_TXD3_BA_DISABLE;
    return v;
}

static inline uint32_t
mwx7925Txd5(uint8_t pid, bool statusHost)
{
    uint32_t v = (uint32_t)pid & MWX7925_TXD5_PID_MASK;
    if (statusHost)
        v |= MWX7925_TXD5_TX_STATUS_HOST;
    return v;
}

static inline uint32_t
mwx7925Txd6(uint8_t msduCnt, bool disMat, bool das, uint8_t txRate)
{
    uint32_t v = (((uint32_t)msduCnt & 0x3fu) << MWX7925_TXD6_MSDU_CNT_SHIFT) |
                 (((uint32_t)txRate & 0x3fu) << MWX7925_TXD6_TX_RATE_SHIFT);
    if (disMat)
        v |= MWX7925_TXD6_DIS_MAT;
    if (das)
        v |= MWX7925_TXD6_DAS;
    return v;
}

#endif /* Mwx7925Txd_h */
