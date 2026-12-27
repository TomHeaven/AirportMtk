#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Cfg.h"

int main()
{
    static_assert(sizeof(struct Mwx7925ConnacConfig) == 328, "connac cfg");
    static_assert(sizeof(struct Mwx7925ChipConfigReq) == 336, "chip cfg req");
    static_assert(sizeof(struct Mwx7925FwLogReq) == 12, "fw log req");
    static_assert(sizeof(struct Mwx7925RtsThreshReq) == 16, "rts req");
    static_assert(sizeof(struct Mwx7925RadioEnReq) == 12, "radio en req");
    static_assert(offsetof(struct Mwx7925ChipConfigReq, config) == 8, "cfg off");
    static_assert(offsetof(struct Mwx7925ChipConfigReq, config.dataSize) == 12,
                  "data_size off");
    static_assert(offsetof(struct Mwx7925ChipConfigReq, config.data) == 16,
                  "data off");
    static_assert(offsetof(struct Mwx7925FwLogReq, ctrl) == 8, "ctrl off");
    static_assert(offsetof(struct Mwx7925RtsThreshReq, lenThresh) == 8,
                  "rts thresh off");
    static_assert(offsetof(struct Mwx7925RtsThreshReq, pktThresh) == 12,
                  "pkt thresh off");
    static_assert(offsetof(struct Mwx7925RadioEnReq, enable) == 8, "en off");
    static_assert(sizeof(struct Mwx7925DevInfoReqHdr) == 4, "dev hdr");
    static_assert(sizeof(struct Mwx7925DevInfoActiveTlv) == 12, "dev tlv");
    static_assert(sizeof(struct Mwx7925DevInfoActiveReq) == 16, "dev req");
    static_assert(offsetof(struct Mwx7925DevInfoActiveReq, tlv.omacAddr) == 10,
                  "dev mac off");
    static_assert(sizeof(struct Mwx7925EepromModeReq) == 12, "eeprom req");
    static_assert(offsetof(struct Mwx7925EepromModeReq, tag) == 4, "ee tag");
    static_assert(offsetof(struct Mwx7925EepromModeReq, len) == 6, "ee len");
    static_assert(offsetof(struct Mwx7925EepromModeReq, bufferMode) == 8,
                  "ee mode");
    static_assert(offsetof(struct Mwx7925EepromModeReq, format) == 9,
                  "ee fmt");
    static_assert(offsetof(struct Mwx7925EepromModeReq, bufLen) == 10,
                  "ee buflen");
    static_assert(sizeof(struct Mwx7925RxFilterReq) == 72, "rx filter req");
    static_assert(offsetof(struct Mwx7925RxFilterReq, tag) == 4, "rxf tag");
    static_assert(offsetof(struct Mwx7925RxFilterReq, mode) == 8, "rxf mode");
    static_assert(offsetof(struct Mwx7925RxFilterReq, fif) == 12, "rxf fif");
    static_assert(offsetof(struct Mwx7925RxFilterReq, bitMap) == 16, "rxf map");
    static_assert(offsetof(struct Mwx7925RxFilterReq, bitOp) == 20, "rxf op");
    static_assert(offsetof(struct Mwx7925RxFilterReq, pad) == 21, "rxf pad");

    assert(MWX7925_CFG_CONNAC_CONFIG_SIZE == 328u &&
           MWX7925_CFG_CHIP_CONFIG_REQ_SIZE == 336u &&
           MWX7925_CFG_FW_LOG_REQ_SIZE == 12u &&
           MWX7925_CFG_RTS_REQ_SIZE == 16u &&
           MWX7925_CFG_RADIO_EN_REQ_SIZE == 12u);
    assert(MWX7925_CFG_CMD_CHIP_CONFIG == 0x0002000eu);
    assert(MWX7925_CFG_CMD_BAND_CONFIG == 0x00020008u);
    assert(MWX7925_CFG_CMD_WSYS_CONFIG == 0x0002000bu);
    assert(MWX7925_CFG_TAG_CHIP_CFG == 2 &&
           MWX7925_CFG_TAG_NIC_CAPA == 3 &&
           MWX7925_CFG_TAG_BAND_RADIO_ENABLE == 0 &&
           MWX7925_CFG_TAG_BAND_RTS_THRESHOLD == 8 &&
           MWX7925_CFG_TAG_WSYS_FW_LOG_CTRL == 0);
    assert(MWX7925_CFG_TAG_DEV_INFO_ACTIVE == 0 &&
           MWX7925_CFG_TAG_BAND_RX_FILTER == 0x0c);
    assert(MWX7925_CFG_CMD_DEV_INFO_UPDATE == 0x00020001u);
    assert(MWX7925_CFG_DEV_INFO_REQ_SIZE == 16u &&
           MWX7925_CFG_RX_FILTER_REQ_SIZE == 72u);
    assert(MWX7925_CFG_EEPROM_REQ_SIZE == 12u);
    assert(MWX7925_CFG_TAG_EFUSE_BUFFER_MODE == 2u);
    assert(MWX7925_CFG_CMD_EFUSE_CTRL == 0x0002002du);
    assert(MWX7925_CFG_EE_MODE_EFUSE == 0u &&
           MWX7925_CFG_EE_MODE_BIN == 1u &&
           MWX7925_CFG_EE_FORMAT_BIN == 0u &&
           MWX7925_CFG_EE_FORMAT_WHOLE == 1u);

    uint8_t buf[336];

    // Chip config string request.
    memset(buf, 0xcc, sizeof(buf));
    assert(!mwx7925CfgBuildChipConfigStr(buf, 335, "KeepFullPwr 0"));
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925CfgBuildChipConfigStr(buf, sizeof(buf), "KeepFullPwr 0"));
    assert(mwx7925GetLe32(buf) == 0);
    assert(mwx7925GetLe16(buf + 4) == 2);
    assert(mwx7925GetLe16(buf + 6) == 332);
    assert(mwx7925GetLe16(buf + 8) == 0);  // config.id
    assert(buf[10] == 0 && buf[11] == 0);  // type / resp_type
    assert(mwx7925GetLe16(buf + 12) == 14); // strlen("KeepFullPwr 0")+1
    assert(mwx7925GetLe16(buf + 14) == 0);  // config.resv
    assert(memcmp(buf + 16, "KeepFullPwr 0", 14) == 0);
    for (unsigned i = 30; i < sizeof(buf); i++)
        assert(buf[i] == 0);
    assert(!mwx7925CfgBuildChipConfigStr(0, sizeof(buf), "x"));
    assert(!mwx7925CfgBuildChipConfigStr(buf, sizeof(buf), 0));

    // Deep sleep: enable -> KeepFullPwr 0, disable -> KeepFullPwr 1.
    assert(mwx7925CfgBuildDeepSleep(buf, sizeof(buf), true));
    assert(mwx7925GetLe16(buf + 12) == 14);
    assert(memcmp(buf + 16, "KeepFullPwr 0", 14) == 0);
    assert(mwx7925CfgBuildDeepSleep(buf, sizeof(buf), false));
    assert(mwx7925GetLe16(buf + 12) == 14);
    assert(memcmp(buf + 16, "KeepFullPwr 1", 14) == 0);

    // Max string length: 319 chars + NUL = 320 fits; 320 chars fails.
    static char longcmd[321];
    memset(longcmd, 'A', 319);
    longcmd[319] = '\0';
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925CfgBuildChipConfigStr(buf, sizeof(buf), longcmd));
    assert(mwx7925GetLe16(buf + 12) == 320);
    assert(buf[16] == 'A' && buf[16 + 318] == 'A' && buf[16 + 319] == 0);
    longcmd[319] = 'A';
    longcmd[320] = '\0';
    assert(!mwx7925CfgBuildChipConfigStr(buf, sizeof(buf), longcmd));

    // FW log control (UNI WSYS_CONFIG tag 0, len 8).
    memset(buf, 0xcc, 20);
    assert(!mwx7925CfgBuildFwLog2Host(buf, 11, 1, 0x55));
    memset(buf, 0xcc, 20);
    assert(mwx7925CfgBuildFwLog2Host(buf, 20, 1, 0x55));
    assert(mwx7925GetLe32(buf) == 0);
    assert(mwx7925GetLe16(buf + 4) == 0);
    assert(mwx7925GetLe16(buf + 6) == 8);
    assert(buf[8] == 1 && buf[9] == 0x55 && buf[10] == 0 && buf[11] == 0);
    assert(!mwx7925CfgBuildFwLog2Host(0, 20, 1, 0));

    // RTS threshold (UNI BAND_CONFIG tag 8, len 12, two LE32 fields).
    memset(buf, 0xcc, 20);
    assert(!mwx7925CfgBuildRtsThresh(buf, 15, 1, 0x12345678u));
    memset(buf, 0xcc, 20);
    assert(mwx7925CfgBuildRtsThresh(buf, 20, 1, 0x12345678u));
    assert(buf[0] == 1 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);
    assert(mwx7925GetLe16(buf + 4) == 8);
    assert(mwx7925GetLe16(buf + 6) == 12);
    assert(mwx7925GetLe32(buf + 8) == 0x12345678u);
    assert(mwx7925GetLe32(buf + 12) == 2u);
    assert(!mwx7925CfgBuildRtsThresh(0, 20, 1, 100));

    // Radio enable (UNI BAND_CONFIG tag 0, len 8).
    memset(buf, 0xcc, 16);
    assert(!mwx7925CfgBuildRadioEn(buf, 11, 2, true));
    memset(buf, 0xcc, 16);
    assert(mwx7925CfgBuildRadioEn(buf, 16, 2, true));
    assert(buf[0] == 2 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);
    assert(mwx7925GetLe16(buf + 4) == 0);
    assert(mwx7925GetLe16(buf + 6) == 8);
    assert(buf[8] == 1 && buf[9] == 0 && buf[10] == 0 && buf[11] == 0);
    assert(mwx7925CfgBuildRadioEn(buf, 16, 2, false));
    assert(buf[8] == 0);
    assert(!mwx7925CfgBuildRadioEn(0, 16, 2, true));

    // DEV_INFO_UPDATE / DEV_INFO_ACTIVE (16 bytes).
    uint8_t mac[6] = {0x02, 0x54, 0x0b, 0xfd, 0x77, 0xe1};
    memset(buf, 0xcc, sizeof(buf));
    assert(!mwx7925CfgBuildDevInfoActive(buf, 15, 2, 1, 1, true, mac));
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925CfgBuildDevInfoActive(buf, sizeof(buf), 2, 1, 1, true, mac));
    assert(buf[0] == 2 && buf[1] == 1 && buf[2] == 0 && buf[3] == 0);
    assert(mwx7925GetLe16(buf + 4) == 0);
    assert(mwx7925GetLe16(buf + 6) == 12);
    assert(buf[8] == 1 && buf[9] == 1);
    assert(memcmp(buf + 10, mac, 6) == 0);
    for (unsigned i = 16; i < 20; i++)
        assert(buf[i] == 0xcc); /* builder writes only 16 bytes */
    assert(mwx7925CfgBuildDevInfoActive(buf, sizeof(buf), 2, 1, 0, false, mac));
    assert(buf[8] == 0 && buf[9] == 0);
    assert(!mwx7925CfgBuildDevInfoActive(0, sizeof(buf), 2, 1, 1, true, mac));
    assert(!mwx7925CfgBuildDevInfoActive(buf, sizeof(buf), 2, 1, 1, true, 0));

    // BAND_CONFIG / SET_MAC80211_RX_FILTER (72 bytes).
    memset(buf, 0xcc, sizeof(buf));
    assert(!mwx7925CfgBuildRxFilter(buf, 71, 1, 0x12345678u, 2, 0x00ff00ffu));
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925CfgBuildRxFilter(buf, sizeof(buf), 1, 0x12345678u, 2,
                                   0x00ff00ffu));
    assert(buf[0] == 1 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);
    assert(mwx7925GetLe16(buf + 4) == 0x0c);
    assert(mwx7925GetLe16(buf + 6) == 68);
    assert(buf[8] == 0); /* fif nonzero -> mode 0 */
    assert(buf[9] == 0 && buf[10] == 0 && buf[11] == 0);
    assert(mwx7925GetLe32(buf + 12) == 0x12345678u);
    assert(mwx7925GetLe32(buf + 16) == 0x00ff00ffu);
    assert(buf[20] == 2);
    for (unsigned i = 21; i < 72; i++)
        assert(buf[i] == 0);
    assert(mwx7925CfgBuildRxFilter(buf, sizeof(buf), 1, 0, 1, 0x10));
    assert(buf[8] == 1); /* fif 0 -> mode 1 */
    assert(mwx7925GetLe32(buf + 12) == 0);
    assert(mwx7925GetLe32(buf + 16) == 0x10u);
    assert(buf[20] == 1);
    assert(!mwx7925CfgBuildRxFilter(0, sizeof(buf), 1, 1, 1, 1));

    // UNI EFUSE_CTRL / EFUSE_BUFFER_MODE (12 bytes).
    static const uint8_t eeRef[12] = {0, 0, 0, 0, 2, 0, 8, 0, 0, 1, 0, 0};
    memset(buf, 0xcc, 20);
    assert(!mwx7925CfgBuildEepromMode(buf, 11));
    memset(buf, 0xcc, 20);
    assert(mwx7925CfgBuildEepromMode(buf, 20));
    assert(memcmp(buf, eeRef, 12) == 0);
    for (unsigned i = 12; i < 20; i++)
        assert(buf[i] == 0xcc); /* builder writes only 12 bytes */
    memset(buf, 0xcc, 12);
    assert(mwx7925CfgBuildEepromMode(buf, 12));
    assert(memcmp(buf, eeRef, 12) == 0);
    assert(!mwx7925CfgBuildEepromMode(0, 20));

    // UNI EDCA_UPDATE (52 bytes: bss_idx hdr + 4 x 12B TLV tag0/len12).
    {
        struct Mwx7925CfgEdcaParam p[4] = {
            { 2, 2, 3, 47 }, { 2, 3, 4, 94 },
            { 3, 4, 10, 0 }, { 7, 4, 10, 128 }
        };
        uint8_t ebuf[60];
        memset(ebuf, 0xcc, sizeof(ebuf));
        assert(mwx7925CfgBuildEdca(ebuf, 51, 0, p) == -1);
        assert(mwx7925CfgBuildEdca(0, sizeof(ebuf), 0, p) == -1);
        assert(mwx7925CfgBuildEdca(ebuf, sizeof(ebuf), 0, 0) == -1);
        memset(ebuf, 0xcc, sizeof(ebuf));
        assert(mwx7925CfgBuildEdca(ebuf, sizeof(ebuf), 1, p) == 52);
        assert(ebuf[0] == 1 && ebuf[1] == 0 && ebuf[2] == 0 && ebuf[3] == 0);
        for (unsigned ac = 0; ac < 4; ac++) {
            const uint8_t *t = ebuf + 4 + ac * 12;
            assert(mwx7925GetLe16(t + 0) == 0);
            assert(mwx7925GetLe16(t + 2) == 12);
            assert(t[4] == ac && t[5] == 0x0f);
            assert(t[6] == p[ac].cwMin && t[7] == p[ac].cwMax);
            assert(mwx7925GetLe16(t + 8) == p[ac].txop);
            assert(t[10] == p[ac].aifs && t[11] == 0);
        }
        for (unsigned i = 52; i < sizeof(ebuf); i++)
            assert(ebuf[i] == 0xcc);
    }

    printf("MWX_7925_CFG_TEST_OK\n");
    return 0;
}
