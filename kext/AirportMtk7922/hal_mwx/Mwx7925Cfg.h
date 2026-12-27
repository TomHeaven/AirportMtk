/*
 * Mwx7925Cfg.h — P10 Connac3 (MT7925) init/config MCU request helpers.
 *
 * Cross-checked against Linux mt7925_mcu.c (mt7925_mcu_chip_config,
 * mt7925_mcu_set_deep_sleep, mt7925_mcu_fw_log_2_host,
 * mt7925_mcu_set_rts_thresh, mt7925_mcu_set_radio_en) and OpenBSD
 * mt7925_mcu_fw_log_2_host / mwx_mcu_set_deep_sleep /
 * mt7925_mcu_set_rts_thresh.
 *
 * Note: OpenBSD's mt7925_mcu_set_rts_thresh declares 16-bit len_thresh/
 * pkt_thresh, while Linux uses two __le32 fields (16-byte request).  This
 * header follows Linux.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Cfg_h
#define Mwx7925Cfg_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Cap.h"

#define MWX7925_CFG_CONNAC_CONFIG_SIZE   328u
#define MWX7925_CFG_CHIP_CONFIG_REQ_SIZE 336u
#define MWX7925_CFG_FW_LOG_REQ_SIZE      12u
#define MWX7925_CFG_RTS_REQ_SIZE         16u
#define MWX7925_CFG_RADIO_EN_REQ_SIZE    12u
#define MWX7925_CFG_CONNAC_DATA_MAX      320u
#define MWX7925_CFG_DEV_INFO_HDR_SIZE    4u
#define MWX7925_CFG_DEV_INFO_ACTIVE_TLV_SIZE 12u
#define MWX7925_CFG_DEV_INFO_REQ_SIZE    16u
#define MWX7925_CFG_RX_FILTER_REQ_SIZE   72u
#define MWX7925_CFG_EEPROM_REQ_SIZE      12u
#define MWX7925_CFG_TAG_EFUSE_BUFFER_MODE 0x02u
#define MWX7925_CFG_EE_MODE_EFUSE        0x00u
#define MWX7925_CFG_EE_MODE_BIN          0x01u
#define MWX7925_CFG_EE_FORMAT_BIN        0x00u
#define MWX7925_CFG_EE_FORMAT_WHOLE      0x01u

/* TLV tags under UNI CHIP_CONFIG/BAND_CONFIG/WSYS_CONFIG */
#define MWX7925_CFG_TAG_CHIP_CFG         0x02u  /* UNI_CHIP_CONFIG_CHIP_CFG */
#define MWX7925_CFG_TAG_NIC_CAPA         0x03u  /* UNI_CHIP_CONFIG_NIC_CAPA */
#define MWX7925_CFG_TAG_BAND_RADIO_ENABLE 0x00u /* UNI_BAND_CONFIG_RADIO_ENABLE */
#define MWX7925_CFG_TAG_BAND_RTS_THRESHOLD 0x08u
#define MWX7925_CFG_TAG_BAND_RX_FILTER   0x0cu
#define MWX7925_CFG_TAG_WSYS_FW_LOG_CTRL 0x00u
#define MWX7925_CFG_TAG_DEV_INFO_ACTIVE  0x00u  /* DEV_INFO_ACTIVE */

/* Commands (encoded with Mwx7925Mcu.h helpers) */
#define MWX7925_CFG_CMD_CHIP_CONFIG      MWX7925_MCU_UNI_CMD_CHIP_CONFIG
#define MWX7925_CFG_CMD_BAND_CONFIG      MWX7925_MCU_UNI_CMD_BAND_CONFIG
#define MWX7925_CFG_CMD_WSYS_CONFIG      MWX7925_MCU_UNI_CMD_WSYS_CONFIG
#define MWX7925_CFG_CMD_DEV_INFO_UPDATE  MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE
#define MWX7925_CFG_CMD_EFUSE_CTRL       MWX7925_MCU_UNI_CMD_EFUSE_CTRL

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925ConnacConfig {
    uint16_t id;
    uint8_t type;
    uint8_t respType;
    uint16_t dataSize;
    uint16_t resv;
    uint8_t data[MWX7925_CFG_CONNAC_DATA_MAX];
} MWX7925_PACKED;

struct Mwx7925ChipConfigReq {
    uint8_t rsv[4];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 332 */
    struct Mwx7925ConnacConfig config;
} MWX7925_PACKED;

struct Mwx7925FwLogReq {
    uint8_t rsv[4];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 8 */
    uint8_t ctrl;
    uint8_t interval;
    uint8_t rsv2[2];
} MWX7925_PACKED;

struct Mwx7925RtsThreshReq {
    uint8_t bandIdx;
    uint8_t rsv1[3];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 12 */
    uint32_t lenThresh;
    uint32_t pktThresh;
} MWX7925_PACKED;

struct Mwx7925RadioEnReq {
    uint8_t bandIdx;
    uint8_t rsv1[3];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 8 */
    uint8_t enable;
    uint8_t rsv2[3];
} MWX7925_PACKED;

struct Mwx7925DevInfoReqHdr {
    uint8_t omacIdx;
    uint8_t bandIdx;
    uint16_t pad;
} MWX7925_PACKED;

struct Mwx7925DevInfoActiveTlv {
    uint16_t tag;
    uint16_t len;       /* sizeof(tlv) = 12 */
    uint8_t active;
    uint8_t linkIdx;
    uint8_t omacAddr[6];
} MWX7925_PACKED;

struct Mwx7925DevInfoActiveReq {
    struct Mwx7925DevInfoReqHdr hdr;
    struct Mwx7925DevInfoActiveTlv tlv;
} MWX7925_PACKED;

/* UNI EFUSE_CTRL/EFUSE_BUFFER_MODE request (Linux mt7925_mcu_set_eeprom):
 * buffer_mode=EE_MODE_EFUSE(0), format=EE_FORMAT_WHOLE(1), buf_len=0. */
struct Mwx7925EepromModeReq {
    uint8_t rsv[4];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 8 */
    uint8_t bufferMode;
    uint8_t format;
    uint16_t bufLen;
} MWX7925_PACKED;

struct Mwx7925RxFilterReq {
    uint8_t bandIdx;
    uint8_t rsv1[3];
    uint16_t tag;
    uint16_t len;       /* sizeof(req) - 4 = 68 */
    uint8_t mode;       /* fif ? 0 : 1 */
    uint8_t rsv2[3];
    uint32_t fif;
    uint32_t bitMap;
    uint8_t bitOp;
    uint8_t pad[51];
} MWX7925_PACKED;

/* ---- builders ---------------------------------------------------------- */
/*
 * Build UNI CHIP_CONFIG/CHIP_CFG string request (Linux mt7925_mcu_chip_config):
 * data_size = strlen(cmd)+1; copies cmd including NUL; other config fields 0.
 */
static inline bool
mwx7925CfgBuildChipConfigStr(uint8_t *dst, uint32_t cap, const char *cmd)
{
    uint32_t n = 0;
    if (dst == 0 || cmd == 0 || cap < MWX7925_CFG_CHIP_CONFIG_REQ_SIZE)
        return false;
    while (cmd[n] != '\0') {
        if (n >= MWX7925_CFG_CONNAC_DATA_MAX - 1u)
            return false;
        n++;
    }
    n++; /* include NUL */
    mwx7925McuZero(dst, MWX7925_CFG_CHIP_CONFIG_REQ_SIZE);
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_CHIP_CFG);
    mwx7925PutLe16(dst + 6, 332u);
    /* config starts at 8: id@8, type@10, resp_type@11, data_size@12 */
    mwx7925PutLe16(dst + 12, (uint16_t)n);
    mwx7925McuCopy(dst + 16, (const uint8_t *)cmd, n);
    return true;
}

/* Build the mt7925_mcu_set_deep_sleep "KeepFullPwr %d" request (!enable). */
static inline bool
mwx7925CfgBuildDeepSleep(uint8_t *dst, uint32_t cap, bool enable)
{
    static const char prefix[] = "KeepFullPwr ";
    char cmd[16];
    uint32_t i;
    for (i = 0; i < sizeof(prefix) - 1u; i++)
        cmd[i] = prefix[i];
    cmd[i++] = enable ? '0' : '1';
    cmd[i] = '\0';
    return mwx7925CfgBuildChipConfigStr(dst, cap, cmd);
}

/* Build UNI WSYS_CONFIG/FW_LOG_CTRL request (12 bytes). */
static inline bool
mwx7925CfgBuildFwLog2Host(uint8_t *dst, uint32_t cap, uint8_t ctrl,
                          uint8_t interval)
{
    if (dst == 0 || cap < MWX7925_CFG_FW_LOG_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_FW_LOG_REQ_SIZE);
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_WSYS_FW_LOG_CTRL);
    mwx7925PutLe16(dst + 6, 8u);
    dst[8] = ctrl;
    dst[9] = interval;
    return true;
}

/* Build UNI BAND_CONFIG/RTS_THRESHOLD request (16 bytes, pkt_thresh=2). */
static inline bool
mwx7925CfgBuildRtsThresh(uint8_t *dst, uint32_t cap, uint8_t bandIdx,
                         uint32_t threshold)
{
    if (dst == 0 || cap < MWX7925_CFG_RTS_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_RTS_REQ_SIZE);
    dst[0] = bandIdx;
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_BAND_RTS_THRESHOLD);
    mwx7925PutLe16(dst + 6, 12u);
    mwx7925PutLe32(dst + 8, threshold);
    mwx7925PutLe32(dst + 12, 2u);
    return true;
}

/* Build UNI BAND_CONFIG/RADIO_ENABLE request (12 bytes). */
static inline bool
mwx7925CfgBuildRadioEn(uint8_t *dst, uint32_t cap, uint8_t bandIdx,
                       bool enable)
{
    if (dst == 0 || cap < MWX7925_CFG_RADIO_EN_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_RADIO_EN_REQ_SIZE);
    dst[0] = bandIdx;
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_BAND_RADIO_ENABLE);
    mwx7925PutLe16(dst + 6, 8u);
    dst[8] = enable ? 1u : 0u;
    return true;
}

/* Build UNI DEV_INFO_UPDATE/DEV_INFO_ACTIVE request (16 bytes). */
static inline bool
mwx7925CfgBuildDevInfoActive(uint8_t *dst, uint32_t cap, uint8_t omacIdx,
                             uint8_t bandIdx, uint8_t linkIdx, bool enable,
                             const uint8_t macAddr[6])
{
    if (dst == 0 || macAddr == 0 ||
        cap < MWX7925_CFG_DEV_INFO_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_DEV_INFO_REQ_SIZE);
    dst[0] = omacIdx;
    dst[1] = bandIdx;
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_DEV_INFO_ACTIVE);
    mwx7925PutLe16(dst + 6, 12u);
    dst[8] = enable ? 1u : 0u;
    dst[9] = linkIdx;
    mwx7925McuCopy(dst + 10, macAddr, 6);
    return true;
}

/* Build UNI BAND_CONFIG/SET_MAC80211_RX_FILTER request (72 bytes). */
static inline bool
mwx7925CfgBuildRxFilter(uint8_t *dst, uint32_t cap, uint8_t bandIdx,
                        uint32_t fif, uint8_t bitOp, uint32_t bitMap)
{
    if (dst == 0 || cap < MWX7925_CFG_RX_FILTER_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_RX_FILTER_REQ_SIZE);
    dst[0] = bandIdx;
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_BAND_RX_FILTER);
    mwx7925PutLe16(dst + 6, 68u);
    dst[8] = (fif != 0) ? 0u : 1u;
    mwx7925PutLe32(dst + 12, fif);
    mwx7925PutLe32(dst + 16, bitMap);
    dst[20] = bitOp;
    return true;
}

/* Build UNI EFUSE_CTRL/EFUSE_BUFFER_MODE request (12 bytes).
 * Mirrors Linux mt7925_mcu_set_eeprom / WTLWireless MtkScan.cpp /
 * mt7925-macos itlmt7925_m3.cpp (bytes: 00 00 00 00 02 00 08 00 00 01 00 00). */
static inline bool
mwx7925CfgBuildEepromMode(uint8_t *dst, uint32_t cap)
{
    if (dst == 0 || cap < MWX7925_CFG_EEPROM_REQ_SIZE)
        return false;
    mwx7925McuZero(dst, MWX7925_CFG_EEPROM_REQ_SIZE);
    mwx7925PutLe16(dst + 4, MWX7925_CFG_TAG_EFUSE_BUFFER_MODE);
    mwx7925PutLe16(dst + 6, 8u);
    dst[8] = MWX7925_CFG_EE_MODE_EFUSE;
    dst[9] = MWX7925_CFG_EE_FORMAT_WHOLE;
    mwx7925PutLe16(dst + 10, 0u);
    return true;
}

/* UNI EDCA_UPDATE (Linux mt7925_mcu_set_tx, OpenBSD mt7925_mcu_set_tx):
 * header { bss_idx, rsv[3] } + 4 TLVs (tag 0, len 12): queue (Linux AC
 * order 0=VO,1=VI,2=BE,3=BK), set=0x0f, cw_min, cw_max, txop LE16, aifs,
 * rsv.  Total 52 bytes. */
#define MWX7925_CFG_EDCA_TAG           0u
#define MWX7925_CFG_EDCA_TLV_SIZE      12u
#define MWX7925_CFG_EDCA_SET_PARAM     0x0fu
#define MWX7925_CFG_EDCA_REQ_SIZE      52u

struct Mwx7925CfgEdcaParam {
    uint8_t aifs;
    uint8_t cwMin;
    uint8_t cwMax;
    uint16_t txop;
};

static inline int32_t
mwx7925CfgBuildEdca(uint8_t *dst, uint32_t cap, uint8_t bssIdx,
                    const struct Mwx7925CfgEdcaParam p[4])
{
    uint32_t ac;

    if (dst == 0 || p == 0 || cap < MWX7925_CFG_EDCA_REQ_SIZE)
        return -1;
    mwx7925McuZero(dst, MWX7925_CFG_EDCA_REQ_SIZE);
    dst[0] = bssIdx;
    for (ac = 0; ac < 4u; ac++) {
        uint8_t *t = dst + 4u + ac * MWX7925_CFG_EDCA_TLV_SIZE;
        mwx7925PutLe16(t + 0, MWX7925_CFG_EDCA_TAG);
        mwx7925PutLe16(t + 2, MWX7925_CFG_EDCA_TLV_SIZE);
        t[4] = (uint8_t)ac;
        t[5] = MWX7925_CFG_EDCA_SET_PARAM;
        t[6] = p[ac].cwMin;
        t[7] = p[ac].cwMax;
        mwx7925PutLe16(t + 8, p[ac].txop);
        t[10] = p[ac].aifs;
        t[11] = 0;
    }
    return (int32_t)MWX7925_CFG_EDCA_REQ_SIZE;
}

#endif /* Mwx7925Cfg_h */
