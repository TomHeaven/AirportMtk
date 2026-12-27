#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Rec.h"

int main()
{
    static_assert(sizeof(struct Mwx7925BssReqHdr) == 4, "bss req hdr");
    static_assert(sizeof(struct Mwx7925BssBasicTlv) == 32, "bss basic");
    static_assert(sizeof(struct Mwx7925BssSecTlv) == 8, "bss sec");
    static_assert(sizeof(struct Mwx7925BssRateTlv) == 16, "bss rate");
    static_assert(sizeof(struct Mwx7925BssQosTlv) == 8, "bss qos");
    static_assert(sizeof(struct Mwx7925BssIfsTimeTlv) == 20, "bss ifs");
    static_assert(sizeof(struct Mwx7925BssRlmTlv) == 16, "bss rlm");
    static_assert(sizeof(struct Mwx7925BssMldTlv) == 20, "bss mld");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, active) == 4, "basic active");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, connType) == 8, "connType");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, bssid) == 14, "bssid");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, bmcTxWlanIdx) == 20, "bmc");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, dtimPeriod) == 24, "dtim");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, staIdx) == 26, "staIdx");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, nonhtBasicPhy) == 28, "nonht");
    static_assert(offsetof(struct Mwx7925BssBasicTlv, linkIdx) == 31, "linkIdx");
    static_assert(offsetof(struct Mwx7925BssRateTlv, basicRate) == 6, "basicRate");
    static_assert(offsetof(struct Mwx7925BssRateTlv, shortPreamble) == 12, "shortPre");
    static_assert(offsetof(struct Mwx7925BssIfsTimeTlv, slotTime) == 8, "slotTime");
    static_assert(offsetof(struct Mwx7925BssIfsTimeTlv, eifsCckTime) == 18, "eifsCck");
    static_assert(offsetof(struct Mwx7925BssRlmTlv, htOpInfo) == 10, "htOpInfo");
    static_assert(offsetof(struct Mwx7925BssRlmTlv, sco) == 11, "sco");
    static_assert(offsetof(struct Mwx7925BssRlmTlv, band) == 12, "rlm band");
    static_assert(offsetof(struct Mwx7925BssRlmTlv, pad) == 13, "rlm pad");
    static_assert(offsetof(struct Mwx7925BssMldTlv, macAddr) == 6, "mld mac");
    static_assert(offsetof(struct Mwx7925BssMldTlv, remapIdx) == 12, "remap");
    static_assert(offsetof(struct Mwx7925BssMldTlv, hybridMode) == 16, "hybrid");

    assert(MWX7925_BSS_REQ_BASE_BYTES == 88u);
    assert(MWX7925_UNI_BSS_INFO_BASIC == 0u && MWX7925_UNI_BSS_INFO_RLM == 2u &&
           MWX7925_UNI_BSS_INFO_RATE == 11u && MWX7925_UNI_BSS_INFO_QBSS == 15u &&
           MWX7925_UNI_BSS_INFO_SEC == 16u && MWX7925_UNI_BSS_INFO_IFS_TIME == 23u &&
           MWX7925_UNI_BSS_INFO_MLD == 26u);
    assert(MWX7925_BSS_CONN_TYPE_STA == 0x00010001u);
    assert(MWX7925_BSS_HR_DSSS_BASIC_RATE == 0x000fu &&
           MWX7925_BSS_OFDM_BASIC_RATE == 0x0540u);
    assert(MWX7925_BSS_BW_20MHZ == 0 && MWX7925_BSS_BW_40MHZ == 1 &&
           MWX7925_BSS_BW_80MHZ == 2 && MWX7925_BSS_BW_160MHZ == 3 &&
           MWX7925_BSS_BW_8080MHZ == 6);

    // Security mode/status derivation (Linux mt7925_mcu_bss_sec_tlv).
    uint8_t mode = 0xff, status = 0xff;
    mwx7925BssSecMode(MWX7925_CIPHER_NONE, &mode, &status);
    assert(mode == 0 && status == 1);
    mwx7925BssSecMode(MWX7925_CIPHER_WEP40, &mode, &status);
    assert(mode == 1 && status == 0);
    mwx7925BssSecMode(MWX7925_CIPHER_WEP104, &mode, &status);
    assert(mode == 1 && status == 0);
    mwx7925BssSecMode(MWX7925_CIPHER_TKIP, &mode, &status);
    assert(mode == 7 && status == 4);
    mwx7925BssSecMode(MWX7925_CIPHER_AES_CCMP, &mode, &status);
    assert(mode == 7 && status == 6);
    mwx7925BssSecMode(MWX7925_CIPHER_GCMP, &mode, &status);
    assert(mode == 11 && status == 8);
    mwx7925BssSecMode(MWX7925_CIPHER_GCMP_256, &mode, &status);
    assert(mode == 11 && status == 8);
    mwx7925BssSecMode(MWX7925_CIPHER_CCMP_256, &mode, &status);
    assert(mode == 0 && status == 1); /* Linux default branch */
    mwx7925BssSecMode(MWX7925_CIPHER_BIP_CMAC_128, &mode, &status);
    assert(mode == 0 && status == 1);

    // Rate defaults by band.
    uint16_t rate = 0;
    uint8_t shortp = 0xff;
    mwx7925BssRateDefaults(1, &rate, &shortp);
    assert(rate == 0x000f && shortp == 1);
    mwx7925BssRateDefaults(2, &rate, &shortp);
    assert(rate == 0x0540 && shortp == 0);
    mwx7925BssRateDefaults(3, &rate, &shortp);
    assert(rate == 0x0540 && shortp == 0);

    // RLM SCA/SCB sector derivation.
    assert(mwx7925BssRlmSco(149, 155) == 1);
    assert(mwx7925BssRlmSco(157, 155) == 3);
    assert(mwx7925BssRlmSco(149, 149) == 0);

    // Full 5 GHz VHT80 args with MLD + RLM (payload 124, msg 172).
    struct Mwx7925BssReqArgs a;
    memset(&a, 0, sizeof(a));
    a.bssIdx = 1;
    a.active = 1;
    a.omacIdx = 2;
    a.bandIdx = 1;
    a.connType = MWX7925_BSS_CONN_TYPE_STA;
    a.connState = 0;
    a.wmmIdx = 1;
    uint8_t bssid[6] = {0xe8, 0x9f, 0x80, 0xe8, 0x73, 0x54};
    memcpy(a.bssid, bssid, 6);
    a.bmcTxWlanIdx = 19;
    a.bcnInterval = 100;
    a.dtimPeriod = 2;
    a.phymode = 0x31;
    a.staIdx = 1;
    a.phymodeExt = 0;
    a.linkIdx = 1;
    a.cipher = MWX7925_CIPHER_AES_CCMP;
    a.band = 2;
    a.bcTrans = 0x1234;
    a.mcTrans = 0x5678;
    a.bcFixedRate = 15;
    a.mcFixedRate = 15;
    a.qos = 1;
    a.slotValid = 1;
    a.slotTime = 9;
    a.includeMld = true;
    a.mldGroupMldId = 0xff;
    a.mldOwnMldId = 33;
    uint8_t mmac[6] = {0x02, 0x54, 0x0b, 0xfd, 0x77, 0xe1};
    memcpy(a.mldMac, mmac, 6);
    a.mldRemapIdx = 0xff;
    a.mldLinkId = 0xff;
    a.mldEmlEnable = 0;
    a.mldMaxLinkNum = 0;
    a.mldHybridMode = 0;
    a.includeRlm = true;
    a.controlChannel = 149;
    a.centerChan = 155;
    a.centerChan2 = 0;
    a.bw = MWX7925_BSS_BW_80MHZ;
    a.txStreams = 2;
    a.rxStreams = 2;
    a.htOpInfo = 4;

    assert(mwx7925BssReqSize(&a) == 124);
    assert(mwx7925BssReqSize(0) == -1);
    uint8_t msg[200];
    memset(msg, 0xcc, sizeof(msg));
    assert(mwx7925BssBuildMsg(msg, sizeof(msg), &a, 3) == 48 + 124);
    assert(mwx7925GetLe32(msg + 0) == 0x410000acu); /* 172 bytes, CMD, Q0 */
    assert(mwx7925GetLe32(msg + 4) == 0x00004000u); /* HDR_FORMAT_CMD */
    assert(mwx7925GetLe16(msg + 32) == 140u);       /* 124 + 16 */
    assert(mwx7925GetLe16(msg + 34) == 0x02u);      /* BSS_INFO_UPDATE */
    assert(msg[37] == 0xa0 && msg[39] == 3 && msg[42] == 0 && msg[43] == 7);

    const uint8_t *p = msg + 48;
    assert(p[0] == 1 && p[1] == 0 && p[2] == 0 && p[3] == 0);
    // BASIC at 4..35
    assert(mwx7925GetLe16(p + 4) == 0 && mwx7925GetLe16(p + 6) == 32);
    assert(p[8] == 1 && p[9] == 2 && p[10] == 2 && p[11] == 1);
    assert(mwx7925GetLe32(p + 12) == 0x00010001u);
    assert(p[16] == 0 && p[17] == 1);
    assert(memcmp(p + 18, bssid, 6) == 0);
    assert(mwx7925GetLe16(p + 24) == 19);
    assert(mwx7925GetLe16(p + 26) == 100);
    assert(p[28] == 2 && p[29] == 0x31);
    assert(mwx7925GetLe16(p + 30) == 1);
    assert(mwx7925GetLe16(p + 32) == 3); /* 5G OFDM */
    assert(p[34] == 0 && p[35] == 1);
    // SEC at 36..43
    assert(mwx7925GetLe16(p + 36) == 16 && mwx7925GetLe16(p + 38) == 8);
    assert(p[40] == 7 && p[41] == 6 && p[42] == 4 && p[43] == 0);
    // RATE at 44..59
    assert(mwx7925GetLe16(p + 44) == 11 && mwx7925GetLe16(p + 46) == 16);
    assert(mwx7925GetLe16(p + 50) == 0x0540);
    assert(mwx7925GetLe16(p + 52) == 0x1234);
    assert(mwx7925GetLe16(p + 54) == 0x5678);
    assert(p[56] == 0 && p[57] == 15 && p[58] == 15 && p[59] == 0);
    // QBSS at 60..67
    assert(mwx7925GetLe16(p + 60) == 15 && mwx7925GetLe16(p + 62) == 8);
    assert(p[64] == 1 && p[65] == 0 && p[66] == 0 && p[67] == 0);
    // MLD at 68..87
    assert(mwx7925GetLe16(p + 68) == 26 && mwx7925GetLe16(p + 70) == 20);
    assert(p[72] == 0xff && p[73] == 33);
    assert(memcmp(p + 74, mmac, 6) == 0);
    assert(p[80] == 0xff && p[81] == 0xff && p[82] == 0 &&
           p[83] == 0 && p[84] == 0);
    assert(p[85] == 0 && p[86] == 0 && p[87] == 0);
    // IFS at 88..107
    assert(mwx7925GetLe16(p + 88) == 23 && mwx7925GetLe16(p + 90) == 20);
    assert(p[92] == 1 && p[93] == 0 && p[94] == 0 && p[95] == 0);
    assert(mwx7925GetLe16(p + 96) == 9);
    assert(mwx7925GetLe16(p + 98) == 0 && mwx7925GetLe16(p + 100) == 0 &&
           mwx7925GetLe16(p + 102) == 0);
    assert(p[104] == 0 && p[105] == 0 && mwx7925GetLe16(p + 106) == 0);
    // RLM at 108..123 (Linux offsets: ht_op_info@10, sco@11, band@12)
    assert(mwx7925GetLe16(p + 108) == 2 && mwx7925GetLe16(p + 110) == 16);
    assert(p[112] == 149 && p[113] == 155 && p[114] == 0 && p[115] == 2);
    assert(p[116] == 2 && p[117] == 2 && p[118] == 4);
    assert(p[119] == 1); /* SCA: control < center */
    assert(p[120] == 2);
    assert(p[121] == 0 && p[122] == 0 && p[123] == 0);

    // Payload-only matches msg payload; capacity checks.
    uint8_t pay[140];
    assert(mwx7925BssBuildReq(pay, sizeof(pay), &a) == 124);
    assert(memcmp(pay, p, 124) == 0);
    assert(mwx7925BssBuildReq(pay, 123, &a) == -1);
    assert(mwx7925BssBuildMsg(msg, 171, &a, 3) == -1);

    // 2.4 GHz minimal request (no MLD, no RLM): 88-byte payload, 136 total.
    struct Mwx7925BssReqArgs b;
    memset(&b, 0, sizeof(b));
    b.bssIdx = 0;
    b.active = 1;
    b.omacIdx = 0x11; /* > EXT_BSSID_START -> hw_bss_idx 0 */
    b.bandIdx = 0;
    b.connType = MWX7925_BSS_CONN_TYPE_STA;
    b.wmmIdx = 0;
    memcpy(b.bssid, bssid, 6);
    b.bcnInterval = 100;
    b.dtimPeriod = 1;
    b.phymode = 0x07;
    b.cipher = MWX7925_CIPHER_NONE;
    b.band = 1;
    b.bcFixedRate = 11;
    b.mcFixedRate = 11;
    b.slotValid = 1;
    b.slotTime = 9;
    assert(mwx7925BssReqSize(&b) == 88);
    memset(msg, 0xcc, sizeof(msg));
    assert(mwx7925BssBuildMsg(msg, sizeof(msg), &b, 1) == 48 + 88);
    assert(mwx7925GetLe32(msg + 0) == 0x41000088u); /* 136 bytes */
    assert(mwx7925GetLe16(msg + 32) == 104u);
    assert(mwx7925GetLe16(msg + 34) == 0x02u);
    const uint8_t *q = msg + 48;
    assert(q[10] == 0); /* hw_bss_idx for omac 0x11 */
    assert(mwx7925GetLe16(q + 4) == 0 && mwx7925GetLe16(q + 6) == 32);
    assert(mwx7925GetLe16(q + 32) == 1); /* 2.4G ERP */
    assert(mwx7925GetLe16(q + 36) == 16 && mwx7925GetLe16(q + 38) == 8);
    assert(q[40] == 0 && q[41] == 1 && q[42] == 0);
    assert(mwx7925GetLe16(q + 44) == 11 && mwx7925GetLe16(q + 46) == 16);
    assert(mwx7925GetLe16(q + 50) == 0x000f);
    assert(q[56] == 1 && q[57] == 11 && q[58] == 11);
    assert(mwx7925GetLe16(q + 60) == 15 && mwx7925GetLe16(q + 62) == 8);
    assert(mwx7925GetLe16(q + 68) == 23 && mwx7925GetLe16(q + 70) == 20);
    assert(q[72] == 1 && mwx7925GetLe16(q + 76) == 9);

    // OMAC 0x10 stays hw_bss_idx 0x10 (Linux uses strict >).
    b.omacIdx = 0x10;
    assert(mwx7925BssBuildReq(pay, sizeof(pay), &b) == 88);
    assert(pay[10] == 0x10);

    // RLM without MLD: RLM starts right after IFS at offset 88.
    b.includeRlm = true;
    b.controlChannel = 157;
    b.centerChan = 155;
    b.bw = MWX7925_BSS_BW_80MHZ;
    b.txStreams = 2;
    b.rxStreams = 2;
    b.htOpInfo = 4;
    assert(mwx7925BssReqSize(&b) == 104);
    assert(mwx7925BssBuildReq(pay, sizeof(pay), &b) == 104);
    assert(mwx7925GetLe16(pay + 88) == 2 && mwx7925GetLe16(pay + 90) == 16);
    assert(pay[88 + 11] == 3); /* SCB: control > center */
    assert(pay[88 + 12] == 1); /* 2.4G band */

    printf("MWX_7925_REC_TEST_OK\n");
    return 0;
}
