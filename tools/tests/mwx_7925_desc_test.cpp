#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Rxd.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925TxFree.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Txd.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Mcu.h"

int main()
{
    // RXD field extraction (OpenBSD MT7925_RXD1/2/3 layout).
    uint32_t rxd1 = 0x123u | MWX7925_RXD1_GROUP_1 | MWX7925_RXD1_GROUP_3 |
                    MWX7925_RXD1_GROUP_5 | (2u << 21) | (1u << 27);
    uint32_t rxd2 = MWX7925_RXD2_HDR_TRANS | (3u << 13) | (5u << 16);
    uint32_t rxd3 = (149u << 8) | (1u << 16) | MWX7925_RXD3_FCS_ERR;
    struct Mwx7925RxdInfo ri;
    memset(&ri, 0, sizeof(ri));
    mwx7925ParseRxd(rxd1, rxd2, rxd3, &ri);
    assert(ri.wlanIdx == 0x123);
    assert(ri.group1 == 1 && ri.group2 == 0 && ri.group3 == 1);
    assert(ri.group4 == 0 && ri.group5 == 1);
    assert(ri.keyId == 2);
    assert(ri.bandIdx == 1);
    assert(ri.hdrTrans == 1);
    assert(ri.hdrOffset == 3);
    assert(ri.secMode == 5);
    assert(ri.chFreq == 149);
    assert(ri.addrType == 1);
    assert(ri.unicast == 1);
    assert(ri.fcsErr == 1);

    // Broadcast addr type (0) and no FCS error.
    mwx7925ParseRxd(0, 0, (42u << 8), &ri);
    assert(ri.wlanIdx == 0 && ri.chFreq == 42);
    assert(ri.unicast == 0 && ri.fcsErr == 0 && ri.secMode == 0);

    // Header gap arithmetic (base 32, +16 per group, +96 for GROUP5).
    assert(mwx7925RxdHeaderGap(0, 0, 100) == 32);
    assert(mwx7925RxdHeaderGap(MWX7925_RXD1_GROUP_1, 0, 100) == 48);
    assert(mwx7925RxdHeaderGap(MWX7925_RXD1_GROUP_4 | MWX7925_RXD1_GROUP_1 |
                               MWX7925_RXD1_GROUP_2 | MWX7925_RXD1_GROUP_3,
                               0, 200) == 32 + 4 * 16);
    assert(mwx7925RxdHeaderGap(MWX7925_RXD1_GROUP_3 | MWX7925_RXD1_GROUP_5,
                               0, 200) == 32 + 16 + 96);
    assert(mwx7925RxdHeaderGap(0, 2, 100) == 36);
    assert(mwx7925RxdHeaderGap(0, 0, 31) == -1);
    // GROUP5 without GROUP3 is not counted in OpenBSD fill_rx.
    assert(mwx7925RxdHeaderGap(MWX7925_RXD1_GROUP_5, 0, 100) == 32);

    // TXFREE parsing: header word (pair/header/stat/count/wlanId) and MSDU
    // data word (two 15-bit IDs) are distinct word types that overlay the
    // same 32-bit word, as in OpenBSD mt7925_mac_tx_free().
    uint32_t thdr = MWX7925_TXF_PAIR | MWX7925_TXF_HEADER |
                    (2u << 28) | (7u << 24) | (0x456u << 12);
    struct Mwx7925TxFreeInfo ti;
    memset(&ti, 0, sizeof(ti));
    mwx7925ParseTxFree(thdr, &ti);
    assert(ti.pair == 1 && ti.header == 1);
    assert(ti.stat == 2 && ti.count == 7);
    assert(ti.wlanId == 0x456);
    // MSDU IDs overlay the same word; they are only consumed from data
    // words (pair/header clear), while header fields are only consumed
    // from header words.
    uint32_t tdata = 0x1234u | (0x5abcu << 15);
    mwx7925ParseTxFree(tdata, &ti);
    assert(ti.pair == 0 && ti.header == 0);
    assert(ti.msduId0 == 0x1234);
    assert(ti.msduId1 == 0x5abc);
    mwx7925ParseTxFree(MWX7925_TXF_MSDU_ID_MASK |
                       (MWX7925_TXF_MSDU_ID_MASK << 15), &ti);
    assert(ti.msduId0 == 0x7fff && ti.msduId1 == 0x7fff);
    assert(ti.msduId0 == MWX7925_TXF_MSDU_ID_INVALID);

    // ---- Connac3 TXD fields (Linux mt76_connac3_mac.h cross-check) ----
    assert(MWX7925_TXD_SIZE_BYTES == 32u);
    assert(mwx7925Txd0(0x1234, MWX7925_TX_TYPE_CT, MWX7925_LMAC_BMC0) ==
           0x22001234u);
    assert(mwx7925Txd0(0x40, MWX7925_TX_TYPE_CMD,
                       MWX7925_TX_MCU_PORT_RX_Q0) == 0x41000040u);

    // TXD1: Linux TGID is GENMASK(13,12)=0x3000 (OpenBSD's 0x00030000
    // mask is overlapping/buggy).  band_idx=1 must land at bit 12.
    uint32_t t1 = mwx7925Txd1(0x456, 0x3f, MWX7925_HDR_FMT_802_11,
                              24, 5, 1, true, false, false);
    assert(t1 == (0x456u | (0x3fu << 25) | (2u << 14) | (24u << 16) |
                  (5u << 21) | (1u << 12) | (1u << 31)));
    assert((t1 & MWX7925_TXD1_TGID_MASK) == 0x1000u);
    // With HDR_INFO=3 (bits 17:16), OpenBSD's buggy 0x00030000 TGID mask
    // would alias those bits; Linux's 0x3000 mask still reads TGID=1.
    uint32_t tg = mwx7925Txd1(0, 0, 0, 3, 0, 1, false, false, false);
    assert((tg & MWX7925_TXD1_TGID_MASK) == 0x1000u);
    assert((tg & 0x00030000u) == 0x00030000u);
    assert(MWX7925_TXD1_TGID_MASK == 0x00003000u);
    // Overlay bits in Linux itself: BIP shares bit 24 with TID bit 3;
    // ETH_802_3 shares bit 20 with HDR_INFO bit 4.
    assert((mwx7925Txd1(0, 0, 0, 0, 8, 0, false, false, false) &
            MWX7925_TXD1_BIP) != 0);
    assert((mwx7925Txd1(0, 0, 0, 16, 0, 0, false, false, false) &
            MWX7925_TXD1_ETH_802_3) != 0);
    assert(MWX7925_TXD1_HDR_FORMAT(MWX7925_HDR_FMT_802_11) == 0x8000u);
    assert(MWX7925_TX_TYPE_CMD == 2u && MWX7925_TX_TYPE_FW == 3u);

    // TXD2: frame/subtype for QoS data (type=2, subtype=8), hdr_pad=2.
    uint32_t t2 = mwx7925Txd2(2, 8);
    assert(t2 == 0x28u);
    assert((MWX7925_TXD2_HDR_PAD_MASK == 0xc00u) &&
           (MWX7925_TXD2_HDR_PAD_SHIFT == 10));
    assert((2u << 10) == 0x800u);

    // TXD3: seq=0xabc, rem_tx_count=15, tx_count=0, HW_AMSDU|BCM|PROTECT|NO_ACK|BA_DISABLE.
    uint32_t t3 = mwx7925Txd3(0xabc, 15, 0, true, true, true, true, true);
    assert(t3 == (0x0abcu << 16 | (15u << 11) | (1u << 28) |
                  (1u << 5) | (1u << 4) | (1u << 1) | (1u << 0)));
    assert(t3 == 0x1abc7833u);

    // TXD5: pid + TX_STATUS_HOST.
    assert(mwx7925Txd5(3, true) == 0x403u);
    assert(mwx7925Txd5(0xff, false) == 0xffu);

    // TXD6: msdu_cnt=1, DAS|DIS_MAT, TX_RATE=15 (OpenBSD basic rates idx).
    assert(mwx7925Txd6(1, true, true, 15) == 0x000f001cu);
    assert((MWX7925_TXD6_MSDU_CNT_MASK == 0x3f0u) &&
           (MWX7925_TXD6_TX_RATE_MASK == 0x003f0000u));

    // TXD7 / TXD9 / TXRATE / TXFREE0 / TXS sanity masks.
    assert(MWX7925_TXD7_TXD_LEN_MASK == 0xc0000000u);
    assert(MWX7925_TXD7_IP_SUM == (1u << 29));
    assert(MWX7925_TXD7_TX_TIME_MASK == 0x3ffu);
    assert(MWX7925_TXD9_WLAN_IDX_MASK == 0x00ffff00u);
    assert((0x123u << MWX7925_TXD9_WLAN_IDX_SHIFT) == 0x00012300u);
    assert(MWX7925_TX_RATE_NSS_MASK == 0x3c00u &&
           MWX7925_TX_RATE_MODE_MASK == 0x3c0u &&
           MWX7925_TX_RATE_IDX_MASK == 0x3fu);
    assert(MWX7925_TXFREE0_PKT_TYPE_MASK == 0xf8000000u &&
           MWX7925_TXFREE0_MSDU_CNT_MASK == 0x03ff0000u &&
           MWX7925_TXFREE0_RX_BYTE_MASK == 0xffffu &&
           MWX7925_TXFREE1_VER_MASK == 0x000f0000u);
    assert(MWX7925_TXS_HDR_SIZE_DW == 4u && MWX7925_TXS_SIZE_DW == 12u);
    assert(MWX7925_TXS0_BW_MASK == 0xe0000000u &&
           MWX7925_TXS0_TID_MASK == 0x1c000000u &&
           MWX7925_TXS0_ACK_TIMEOUT == (1u << 16) &&
           MWX7925_TXS0_TX_STATUS_HOST == (1u << 15) &&
           MWX7925_TXS0_TX_RATE_MASK == 0x3fffu);

    // ---- Connac3 MCU transport (Linux mt7925_mcu.c / mt76_connac_mcu.h) ----
    static_assert(sizeof(struct Mwx7925McuRxdHdr) == 12, "rxd hdr");
    static_assert(sizeof(struct Mwx7925McuUniTxd) == 48, "uni txd");
    static_assert(sizeof(struct Mwx7925McuTxd) == 64, "txd");
    static_assert(sizeof(struct Mwx7925TlvHdr) == 4, "tlv");
    static_assert(sizeof(struct Mwx7925McuUniEvent) == 8, "uni event");
    static_assert(sizeof(struct Mwx7925ScanHdr) == 4, "scan hdr");
    static_assert(sizeof(struct Mwx7925ScanReqTlv) == 20, "scan req");
    static_assert(sizeof(struct Mwx7925ScanSsidTlv) == 368, "scan ssid");
    static_assert(sizeof(struct Mwx7925ScanBssidTlv) == 16, "scan bssid");
    static_assert(sizeof(struct Mwx7925ScanChanInfoTlv) == 136, "scan chan");
    static_assert(sizeof(struct Mwx7925ScanIeTlv) == 8, "scan ie");
    static_assert(sizeof(struct Mwx7925ScanMiscTlv) == 12, "scan misc");
    static_assert(offsetof(struct Mwx7925ScanHdr, tlvNum) == 2, "tlv num");
    static_assert(offsetof(struct Mwx7925ScanReqTlv, funcMaskExt) == 16,
                  "func mask ext");

    assert(MWX7925_MCU_RXD_BASE_BYTES == 32u);
    assert(MWX7925_MCU_RXD_HDR_BYTES == 12u);
    assert(MWX7925_MCU_RXD_FIXED_SIZE == 44u);
    assert(MWX7925_MCU_SCAN_DONE_TLV_OFFSET == 48u);
    assert(MWX7925_MCU_PKT_ID == 0xa0u);
    assert(MWX7925_MCU_PQ_ID(MWX7925_MCU_TX_PORT_IDX_MCU,
                             MWX7925_TX_MCU_PORT_RX_Q0) == 0x8000u);

    // Command encoding cross-checked with OpenBSD/Linux numeric IDs.
    assert(MWX7925_MCU_UNI_CMD_SCAN_REQ == 0x00020016u);
    assert(MWX7925_MCU_UNI_CMD_HIF_CTRL == 0x00020007u);
    assert(MWX7925_MCU_UNI_CMD_CHIP_CONFIG == 0x0002000eu);
    assert(MWX7925_MCU_UNI_QUERY(MWX7925_MCU_UNI_ID_SCAN_REQ) ==
           0x00030016u);
    assert(MWX7925_MCU_EXT_CMD(0x01) == 0x000001edu);
    assert(MWX7925_MCU_EXT_QUERY(0x87) == 0x000187edu);
    assert(MWX7925_MCU_CE_CMD(0xc0) == 0x000400c0u);
    assert(MWX7925_MCU_CE_QUERY(0xc0) == 0x000500c0u);
    assert(MWX7925_MCU_WA_CMD(0x04) == 0x00080004u);
    assert(MWX7925_MCU_UNI_EVENT_SCAN_DONE == 0x0eu);
    assert(MWX7925_MCU_UNI_EVENT_COREDUMP == 0x0au);
    assert(MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT == (1u << 2));
    assert(MWX7925_MCU_UNI_SCAN_REQ == 1u &&
           MWX7925_MCU_UNI_SCAN_SSID == 10u &&
           MWX7925_MCU_UNI_SCAN_IE == 13u);

    // RXD parse (bytes at 32..43 after 32-byte base).
    uint8_t rxd[48];
    memset(rxd, 0, sizeof(rxd));
    for (int i = 0; i < 32; i++)
        rxd[i] = (uint8_t)i;
    mwx7925PutLe16(rxd + 32, 0x1122);
    mwx7925PutLe16(rxd + 34, 0x3344);
    rxd[36] = 0x0e;
    rxd[37] = 5;
    rxd[38] = MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT;
    rxd[40] = 0x87;
    rxd[43] = 3;
    struct Mwx7925McuRxdInfo mi;
    memset(&mi, 0, sizeof(mi));
    assert(mwx7925ParseMcuRxd(rxd, 43, &mi) == false);
    assert(mwx7925ParseMcuRxd(rxd, 48, &mi) == true);
    assert(mi.len == 0x1122 && mi.pktTypeId == 0x3344);
    assert(mi.eid == 0x0e && mi.seq == 5 && mi.option == 0x04);
    assert(mi.extEid == 0x87 && mi.s2dIndex == 3);
    assert(mi.isUnsolicited == true && mi.isResult == false);
    rxd[38] = 0;
    rxd[36] = MWX7925_MCU_UNI_EVENT_RESULT;
    assert(mwx7925ParseMcuRxd(rxd, 48, &mi) == true);
    assert(mi.isUnsolicited == false && mi.isResult == true);

    // UNI TXD builder.
    uint8_t uni[48];
    mwx7925McuFillUniTxd(uni, MWX7925_MCU_UNI_CMD_SCAN_REQ, 100, 5);
    assert(mwx7925GetLe32(uni + 0) == 0x41000094u); /* 148 bytes, CMD, Q0 */
    assert(mwx7925GetLe32(uni + 4) == 0x00004000u); /* HDR_FORMAT_CMD */
    assert(mwx7925GetLe16(uni + 32) == 116u);       /* 100 + 16 */
    assert(mwx7925GetLe16(uni + 34) == 0x16u);
    assert(uni[37] == 0xa0 && uni[39] == 5);
    assert(uni[40] == 0 && uni[41] == 0);           /* checksum 0 */
    assert(uni[42] == MWX7925_MCU_S2D_H2N);
    assert(uni[43] == 0x7u);                        /* UNI_EXT_ACK */
    mwx7925McuFillUniTxd(uni, MWX7925_MCU_UNI_QUERY(MWX7925_MCU_UNI_ID_SCAN_REQ),
                         0, 1);
    assert(mwx7925GetLe32(uni + 0) == 0x41000030u); /* 48 bytes */
    assert(mwx7925GetLe16(uni + 32) == 16u);
    assert(uni[43] == 0x3u);                        /* UNI_QUERY_ACK */
    mwx7925McuFillUniTxd(uni, MWX7925_MCU_UNI_CMD_HIF_CTRL, 4, 2);
    assert(uni[43] == 0x6u);                        /* ACK cleared */
    mwx7925McuFillUniTxd(uni, MWX7925_MCU_UNI_CMD_CHIP_CONFIG, 4, 2);
    assert(uni[43] == 0x6u);
    mwx7925McuFillUniTxd(uni, MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_TESTMODE_CTRL),
                         4, 2);
    assert(uni[43] == 0x6u);
    assert(mwx7925McuUniOption(MWX7925_MCU_UNI_QUERY(MWX7925_MCU_UNI_ID_TESTMODE_RX_STAT)) == 0x2u);

    // Non-UNI TXD builder.
    uint8_t td[64];
    mwx7925McuFillTxd(td, MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL), 4, 7);
    assert(mwx7925GetLe32(td + 0) == 0x41000044u);  /* 64 + 4 = 68 */
    assert(mwx7925GetLe32(td + 4) == 0x00004000u);
    assert(mwx7925GetLe16(td + 32) == 36u);          /* 4 + 32 */
    assert(mwx7925GetLe16(td + 34) == 0x8000u);      /* MCU_PQ_ID(1,0x20) */
    assert(td[36] == 0x10 && td[37] == 0xa0 && td[39] == 7);
    assert(td[41] == 0 && td[43] == 0 && td[38] == 3u); /* Q_NA */
    assert(td[42] == MWX7925_MCU_S2D_H2N);
    mwx7925McuFillTxd(td, MWX7925_MCU_EXT_CMD(0x32), 8, 1);
    assert(td[36] == 0xed && td[41] == 0x32);
    assert(td[38] == 1u && td[43] == 1u);
    assert(td[42] == MWX7925_MCU_S2D_H2N);
    mwx7925McuFillTxd(td, MWX7925_MCU_EXT_QUERY(0x32), 8, 1);
    assert(td[38] == 0u && td[43] == 1u);
    mwx7925McuFillTxd(td, MWX7925_MCU_EXT_CMD(0x32) | MWX7925_MCU_CMD_WA_BIT,
                      8, 1);
    assert(td[42] == MWX7925_MCU_S2D_H2C);
    mwx7925McuFillTxd(td, MWX7925_MCU_CE_CMD(0xc0), 4, 1);
    assert(td[36] == 0xc0 && td[41] == 0 && td[38] == 1u && td[43] == 0u);
    assert(mwx7925McuIsFwScatter(MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_SCATTER)));
    assert(!mwx7925McuIsFwScatter(MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL)));

    // TLV parse: two consecutive TLVs + malformed inputs.
    uint8_t tlvbuf[32];
    memset(tlvbuf, 0, sizeof(tlvbuf));
    mwx7925TlvWriteHdr(tlvbuf, 1, 20);
    mwx7925PutLe32(tlvbuf + 4, 0xdeadbeef);
    mwx7925TlvWriteHdr(tlvbuf + 20, 12, 12);
    struct Mwx7925TlvView tv;
    uint32_t used = 0;
    assert(mwx7925TlvNext(tlvbuf, 32, &used, &tv) == true);
    assert(tv.tag == 1 && tv.len == 20 && tv.dataLen == 16);
    assert(mwx7925GetLe32(tv.data) == 0xdeadbeef);
    uint32_t used2 = 0;
    assert(mwx7925TlvNext(tlvbuf + used, 32 - used, &used2, &tv) == true);
    assert(tv.tag == 12 && tv.len == 12 && tv.dataLen == 8);
    assert(used2 == 12);
    uint8_t bad[8];
    memset(bad, 0, sizeof(bad));
    mwx7925PutLe16(bad, 1);
    mwx7925PutLe16(bad + 2, 3); /* len < 4 */
    assert(mwx7925TlvNext(bad, 8, &used, &tv) == false);
    mwx7925PutLe16(bad + 2, 100); /* len > remaining */
    assert(mwx7925TlvNext(bad, 8, &used, &tv) == false);
    assert(mwx7925TlvNext(bad, 3, &used, &tv) == false);

    // UNI event (cid + status) payload.
    uint8_t uev[8];
    memset(uev, 0, sizeof(uev));
    uev[0] = 0x16;
    mwx7925PutLe32(uev + 4, 0x12345678);
    uint8_t evCid = 0;
    uint32_t evStatus = 0;
    assert(mwx7925ParseUniEvent(uev, 7, &evCid, &evStatus) == false);
    assert(mwx7925ParseUniEvent(uev, 8, &evCid, &evStatus) == true);
    assert(evCid == 0x16 && evStatus == 0x12345678u);
    assert(MWX7925_MCU_SCAN_DONE_TLV_OFFSET ==
           MWX7925_MCU_RXD_FIXED_SIZE + 4u);

    // ---- Scan command builder (Linux mt7925_mcu_hw_scan / OpenBSD) ----
    static_assert(sizeof(struct Mwx7925McuScanChinfoEvent) == 4, "chinfo");
    static_assert(sizeof(struct Mwx7925HwScanDone) == 476, "hw scan done");
    static_assert(offsetof(struct Mwx7925HwScanDone, beaconScanNum) == 8,
                  "scan done beacon_scan_num");
    static_assert(offsetof(struct Mwx7925HwScanDone, alpha2) == 17,
                  "scan done alpha2");
    static_assert(offsetof(struct Mwx7925HwScanDone, channelNum) == 20,
                  "scan done channel_num");
    static_assert(offsetof(struct Mwx7925HwScanDone, channelIdleTime) == 84,
                  "scan done idle time");
    static_assert(offsetof(struct Mwx7925HwScanDone, beaconProbeNum) == 212,
                  "scan done beacon_probe_num");
    static_assert(offsetof(struct Mwx7925HwScanDone, mdrdyCount) == 276,
                  "scan done mdrdy_count");
    static_assert(offsetof(struct Mwx7925HwScanDone, beacon2gNum) == 340,
                  "scan done beacon_2g_num");
    static_assert(offsetof(struct Mwx7925HwScanDone, beacon5gNum) == 344,
                  "scan done beacon_5g_num");
    static_assert(offsetof(struct Mwx7925HwScanDone, channelScanTime) == 348,
                  "scan done channel_scan_time");
    assert(MWX7925_SCAN_BASE_PAYLOAD_BYTES == 556u);
    assert(MWX7925_SCAN_FUNC_RANDOM_MAC == 0x1u &&
           MWX7925_SCAN_FUNC_RNR_SCAN == 0x8u &&
           MWX7925_SCAN_FUNC_SPLIT_SCAN == 0x20u);

    struct Mwx7925ScanReqArgs sa;
    memset(&sa, 0, sizeof(sa));
    sa.seqNum = 0x85; /* seq 5 | band_idx 1 << 7 */
    sa.bssIdx = 1;
    sa.scanType = 1;
    sa.probeReqNum = 2;
    sa.scanFunc = MWX7925_SCAN_FUNC_SPLIT_SCAN | MWX7925_SCAN_FUNC_RANDOM_MAC;
    sa.channelDwellTime = 40;
    sa.timeoutValue = 120;
    sa.probeDelayTime = 5;
    sa.ssidType = 4;
    sa.ssidsNum = 1;
    sa.ssids[0].len = 4;
    memcpy(sa.ssids[0].ssid, "test", 4);
    for (int i = 0; i < 6; i++)
        sa.bssid[i] = 0xff;
    sa.channelType = 4;
    sa.channelsNum = 2;
    sa.channels[0].band = 1;
    sa.channels[0].channelNum = 6;
    sa.channels[1].band = 2;
    sa.channels[1].channelNum = 149;
    uint8_t rmac[6] = {0x02, 0, 0, 0, 0, 0x01};
    memcpy(sa.randomMac, rmac, 6);
    uint8_t iebytes[4] = {'a', 'b', 'c', 'd'};
    sa.ieCount = 1;
    sa.ies[0].band = 1;
    sa.ies[0].len = 4;
    sa.ies[0].data = iebytes;

    assert(mwx7925McuScanReqSize(&sa) == 568);
    assert(mwx7925McuScanReqSize(0) == -1);

    uint8_t scanmsg[640];
    memset(scanmsg, 0xcc, sizeof(scanmsg));
    int32_t scanlen = mwx7925McuBuildScanMsg(scanmsg, sizeof(scanmsg), &sa, 9);
    assert(scanlen == 48 + 568);
    assert(mwx7925GetLe32(scanmsg + 0) == 0x41000268u); /* 616 bytes, CMD, Q0 */
    assert(mwx7925GetLe32(scanmsg + 4) == 0x00004000u);
    assert(mwx7925GetLe16(scanmsg + 32) == 584u);  /* 568 + 16 */
    assert(mwx7925GetLe16(scanmsg + 34) == 0x16u); /* SCAN_REQ */
    assert(scanmsg[37] == 0xa0 && scanmsg[39] == 9);
    assert(scanmsg[43] == 0x7u);

    const uint8_t *p = scanmsg + 48;
    assert(p[0] == 0x85 && p[1] == 1 && mwx7925GetLe16(p + 2) == 6);
    // UNI_SCAN_REQ at payload+4 (tag=1, len=20)
    assert(mwx7925GetLe16(p + 4) == 1 && mwx7925GetLe16(p + 6) == 20);
    assert(p[8] == 1 && p[9] == 2 && p[10] == 0x21 && p[11] == 0);
    assert(mwx7925GetLe16(p + 12) == 0 && mwx7925GetLe16(p + 14) == 40);
    assert(mwx7925GetLe16(p + 16) == 120 && mwx7925GetLe16(p + 18) == 5);
    assert(mwx7925GetLe32(p + 20) == 0);
    // UNI_SCAN_SSID at payload+24 (tag=10, len=368)
    assert(mwx7925GetLe16(p + 24) == 10 && mwx7925GetLe16(p + 26) == 368);
    assert(p[28] == 4 && p[29] == 1);
    assert(mwx7925GetLe32(p + 32) == 4 &&
           memcmp(p + 36, "test", 4) == 0);
    // UNI_SCAN_BSSID at payload+392 (tag=11, len=16)
    assert(mwx7925GetLe16(p + 392) == 11 && mwx7925GetLe16(p + 394) == 16);
    for (int i = 0; i < 6; i++)
        assert(p[396 + i] == 0xff);
    // UNI_SCAN_CHANNEL at payload+408 (tag=12, len=136)
    assert(mwx7925GetLe16(p + 408) == 12 && mwx7925GetLe16(p + 410) == 136);
    assert(p[412] == 4 && p[413] == 2);
    assert(p[416] == 1 && p[417] == 6 && p[418] == 2 && p[419] == 149);
    // UNI_SCAN_MISC at payload+544 (tag=14, len=12)
    assert(mwx7925GetLe16(p + 544) == 14 && mwx7925GetLe16(p + 546) == 12);
    assert(memcmp(p + 548, rmac, 6) == 0);
    // UNI_SCAN_IE at payload+556 (tag=13, len=8+4=12)
    assert(mwx7925GetLe16(p + 556) == 13 && mwx7925GetLe16(p + 558) == 12);
    assert(mwx7925GetLe16(p + 560) == 4 && p[562] == 1);
    assert(memcmp(p + 564, "abcd", 4) == 0);

    // Payload-only builder must match the message payload byte-for-byte.
    uint8_t scanpay[600];
    assert(mwx7925McuBuildScanReq(scanpay, sizeof(scanpay), &sa) == 568);
    assert(memcmp(scanpay, p, 568) == 0);
    assert(mwx7925McuBuildScanReq(scanpay, 567, &sa) == -1);
    assert(mwx7925McuBuildScanMsg(scanmsg, 615, &sa, 9) == -1);

    // Passive/empty scan: 5 TLVs, base 556-byte payload.
    struct Mwx7925ScanReqArgs sb;
    memset(&sb, 0, sizeof(sb));
    sb.seqNum = 3;
    for (int i = 0; i < 6; i++)
        sb.bssid[i] = 0xff;
    assert(mwx7925McuScanReqSize(&sb) == 556);
    assert(mwx7925McuBuildScanMsg(scanmsg, sizeof(scanmsg), &sb, 1) == 604);
    assert(mwx7925GetLe32(scanmsg + 0) == 0x4100025cu); /* 604 bytes */
    assert(mwx7925GetLe16(scanmsg + 48 + 2) == 5);
    assert(scanmsg[48 + 8] == 0 && scanmsg[48 + 28] == 0 &&
           scanmsg[48 + 412] == 0 && scanmsg[48 + 413] == 0);

    // P10-4q: directed probe with max 32-byte SSID and non-FCC 38 channels.
    {
        struct Mwx7925ScanReqArgs sd = sa;
        memset(&sd, 0, sizeof(sd));
        sd.seqNum = 0x86;
        sd.scanType = 1;
        sd.probeReqNum = 2;
        sd.scanFunc = MWX7925_SCAN_FUNC_SPLIT_SCAN;
        sd.channelMinDwellTime = 60;
        sd.channelDwellTime = 120;
        sd.ssidType = 4;
        sd.ssidsNum = 1;
        sd.ssids[0].len = 32;
        memset(sd.ssids[0].ssid, 'A', 32);
        for (int i = 0; i < 6; i++)
            sd.bssid[i] = 0xff;
        sd.channelType = 4;
        static const uint8_t d2[13] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
        static const uint8_t d5[25] = {
            36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116,
            120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165
        };
        for (int i = 0; i < 13; i++) {
            sd.channels[sd.channelsNum].band = 1;
            sd.channels[sd.channelsNum].channelNum = d2[i];
            sd.channelsNum++;
        }
        for (int i = 0; i < 25; i++) {
            sd.channels[sd.channelsNum].band = 2;
            sd.channels[sd.channelsNum].channelNum = d5[i];
            sd.channelsNum++;
        }
        assert(sd.channelsNum == 38);
        assert(mwx7925McuScanReqSize(&sd) == 556);
        uint8_t spay[556];
        assert(mwx7925McuBuildScanReq(spay, sizeof(spay), &sd) == 556);
        assert(spay[8] == 1 && spay[9] == 2);          /* active, 2 probes */
        assert(spay[28] == 4 && spay[29] == 1);        /* specific, 1 SSID */
        assert(mwx7925GetLe32(spay + 32) == 32 &&
               memcmp(spay + 36, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", 32) == 0);
        assert(spay[412] == 4 && spay[413] == 38);
        assert(spay[416] == 1 && spay[417] == 1);      /* ch 1 */
        assert(spay[416 + 2 * 37] == 2 &&
               spay[417 + 2 * 37] == 165);             /* last ch 165 */
        /* Passive WCL scan: scanType=0, probeReqNum=0, wildcard. */
        struct Mwx7925ScanReqArgs sp = sd;
        memset(&sp, 0, sizeof(sp));
        sp.seqNum = 0x87;
        sp.ssidType = 1;
        sp.ssidsNum = 0;
        sp.scanType = 0;
        sp.probeReqNum = 0;
        for (int i = 0; i < 6; i++)
            sp.bssid[i] = 0xff;
        sp.channelType = 4;
        sp.channelsNum = 1;
        sp.channels[0].band = 1;
        sp.channels[0].channelNum = 6;
        uint8_t ppay[556];
        assert(mwx7925McuBuildScanReq(ppay, sizeof(ppay), &sp) == 556);
        assert(ppay[8] == 0 && ppay[9] == 0);
        assert(ppay[28] == 1 && ppay[29] == 0);
    }

    // Invalid arg validation.
    struct Mwx7925ScanReqArgs badargs = sa;
    badargs.ssidsNum = 11;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.channelsNum = 65;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.ieCount = 5;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.ssids[0].len = 33;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.ies[0].data = 0;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.ies[0].len = 0;
    assert(mwx7925McuScanReqSize(&badargs) == -1);
    badargs = sa;
    badargs.ies[0].len = 0xffffu - 7u;
    assert(mwx7925McuScanReqSize(&badargs) == -1);

    /* P10-4x: unsolicited HIF_CTRL event parser (TLV at 48). */
    {
        assert(MWX7925_MCU_UNI_EVENT_HIF_CTRL == 0x03u);
        uint8_t hev[48 + 8 + 20];
        memset(hev, 0, sizeof(hev));
        /* Unknown TLV first (tag 9, len 8) then basic TLV (tag 0, len 20). */
        mwx7925TlvWriteHdr(hev + 48, 9, 8);
        uint8_t *t = hev + 48 + 8;
        mwx7925TlvWriteHdr(t, 0, 20);
        t[4] = 7;                       /* cid */
        mwx7925PutLe32(t + 8, 0x12345678u); /* status */
        t[12] = 2;                      /* hif_type */
        t[13] = 2;                      /* tx idle */
        t[14] = 2;                      /* rx idle */
        t[15] = 1;                      /* hifsuspend */
        struct Mwx7925HifCtrlEvent he;
        assert(!mwx7925ParseHifCtrlEvent(hev, 47, &he));
        assert(!mwx7925ParseHifCtrlEvent(0, sizeof(hev), &he));
        assert(mwx7925ParseHifCtrlEvent(hev, sizeof(hev), &he));
        assert(he.found && he.cid == 7 && he.status == 0x12345678u);
        assert(he.hifType == 2 && he.txStatus == 2 && he.rxStatus == 2 &&
               he.suspend == 1);
        /* Resume event: hifsuspend=0. */
        t[15] = 0;
        assert(mwx7925ParseHifCtrlEvent(hev, sizeof(hev), &he));
        assert(he.found && he.suspend == 0);
        /* Short TLV: no basic found. */
        uint8_t hshort[48 + 8];
        memset(hshort, 0, sizeof(hshort));
        mwx7925TlvWriteHdr(hshort + 48, 0, 8);
        assert(!mwx7925ParseHifCtrlEvent(hshort, sizeof(hshort), &he));
        assert(!he.found);
    }

    // ---- Scan-done event parser (48-byte prefix + TLVs) ----
    uint8_t ev[520];
    memset(ev, 0xaa, sizeof(ev));
    // BASIC TLV at 48: tag 0, len 4+348
    mwx7925TlvWriteHdr(ev + 48, 0, 352);
    uint8_t *bd = ev + 52;
    bd[0] = 7;
    bd[1] = 1;
    bd[2] = 2;
    bd[3] = 36;
    bd[4] = 13;
    bd[5] = 2;
    bd[6] = 1;
    mwx7925PutLe32(bd + 8, 0x11223344u);
    mwx7925PutLe32(bd + 340, 0x55667788u);
    mwx7925PutLe32(bd + 344, 0x99aabbccu);
    // CHNLINFO TLV at 400: tag 2, len 8
    mwx7925TlvWriteHdr(ev + 400, 2, 8);
    ev[404] = 13;
    ev[405] = 'U';
    ev[406] = 'S';
    ev[407] = 0;
    // NLO TLV at 408: tag 3, len 4
    mwx7925TlvWriteHdr(ev + 408, 3, 4);

    struct Mwx7925ScanDoneInfo sd;
    memset(&sd, 0, sizeof(sd));
    assert(mwx7925ParseScanDoneEvent(ev, 47, &sd) == false);
    assert(mwx7925ParseScanDoneEvent(ev, 412, &sd) == true);
    assert(sd.tlvCount == 3);
    assert(sd.hasBasic == true && sd.basicDataLen == 348);
    assert(sd.seqNum == 7 && sd.sparseChannelNum == 1);
    assert(sd.sparseBand == 2 && sd.sparseChannel == 36);
    assert(sd.completeChannelNum == 13 && sd.currentState == 2 &&
           sd.version == 1);
    assert(sd.beaconScanNum == 0x11223344u &&
           sd.beacon2gNum == 0x55667788u &&
           sd.beacon5gNum == 0x99aabbccu);
    assert(sd.hasChnlInfo == true && sd.nrChan == 13);
    assert(sd.alpha2[0] == 'U' && sd.alpha2[1] == 'S' &&
           sd.alpha2[2] == 0);
    assert(sd.hasNlo == true);

    // No TLVs after the prefix.
    assert(mwx7925ParseScanDoneEvent(ev, 48, &sd) == true);
    assert(sd.tlvCount == 0 && !sd.hasBasic && !sd.hasChnlInfo && !sd.hasNlo);

    // Short BASIC payload (347 bytes) is ignored.
    uint8_t evshort[48 + 4 + 347];
    memset(evshort, 0, sizeof(evshort));
    mwx7925TlvWriteHdr(evshort + 48, 0, 4 + 347);
    assert(mwx7925ParseScanDoneEvent(evshort, sizeof(evshort), &sd) == true);
    assert(sd.tlvCount == 1 && !sd.hasBasic);

    // Malformed second TLV stops iteration after BASIC.
    uint8_t evbad[412];
    memcpy(evbad, ev, sizeof(evbad));
    mwx7925PutLe16(evbad + 402, 3); /* CHNLINFO len < 4 */
    assert(mwx7925ParseScanDoneEvent(evbad, sizeof(evbad), &sd) == true);
    assert(sd.tlvCount == 1 && sd.hasBasic && !sd.hasChnlInfo && !sd.hasNlo);

    printf("MWX_7925_DESC_TEST_OK\n");
    return 0;
}
