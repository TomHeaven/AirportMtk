#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Rxd.h"

int main()
{
    // Rssi conversion matches Linux to_rssi().
    assert(mwx7925RxdRssiFromRcpi(220) == 0);
    assert(mwx7925RxdRssiFromRcpi(142) == -39);
    assert(mwx7925RxdRssiFromRcpi(218) == -1);
    assert(mwx7925RxdRssiFromRcpi(0) == -110);
    assert(mwx7925RxdRssiFromRcpi(255) == 17);

    // Full synthetic frame: base 32 + G4+G1+G2+G3 (64) + G5 (96)
    // + removePad(2)*2 + 24-byte 802.11 header = 220 bytes.
    uint8_t buf[220];
    memset(buf, 0, sizeof(buf));
    uint32_t rxd0 = 220u | (0x1au << 16) | (2u << 27);
    uint32_t rxd1 = 0x123u | (0x1fu << 16) | (2u << 21) | (1u << 27) |
                    MWX7925_RXD1_CM | MWX7925_RXD1_ICV_ERR |
                    MWX7925_RXD1_SEC_DONE;
    uint32_t rxd2 = MWX7925_RXD2_HDR_TRANS | (2u << 13) | (5u << 16) |
                    0x15u | (24u << 8);
    uint32_t rxd3 = 0xabu | (149u << 8) | (1u << 16) |
                    MWX7925_RXD3_HTC_VLD | MWX7925_RXD3_BEACON_MC |
                    MWX7925_RXD3_BEACON_UC | MWX7925_RXD3_CO_ANT |
                    MWX7925_RXD3_IP_SUM | MWX7925_RXD3_UDP_TCP_SUM |
                    MWX7925_RXD3_VLAN2ETH;
    mwx7925PutLe32(buf + 0, rxd0);
    mwx7925PutLe32(buf + 4, rxd1);
    mwx7925PutLe32(buf + 8, rxd2);
    mwx7925PutLe32(buf + 12, rxd3);
    mwx7925PutLe32(buf + 16, 1u); // rxd4 payload format
    // Group 4 at 32
    mwx7925PutLe32(buf + 32, 0x0088u);
    mwx7925PutLe32(buf + 40, 0x1234u | (5u << 16));
    // Group 1 at 48: raw IV bytes data[0..5], status->iv reversed
    buf[48] = 0x5a; buf[49] = 0x5b; buf[50] = 0x5c;
    buf[51] = 0x5d; buf[52] = 0x5e; buf[53] = 0x5f;
    // Group 2 at 64: timestamp
    mwx7925PutLe32(buf + 64, 0x12345678u);
    // Group 3 at 80: P-RXV v0/v2/v3
    mwx7925PutLe32(buf + 80, 0x188bu);          // rate 11, nsts=1, txbf, ldpc
    mwx7925PutLe32(buf + 88, 0x0540222au);      // bw=2, gi=1, dcm, stbc=1, mode=4, ru=0x15
    mwx7925PutLe32(buf + 92, 0x78aa9c8eu);      // rcpi 0x8e,0x9c,0xaa,0x78
    // Group 5 at 96..191 skipped; padding 192..195; header 196..219
    for (unsigned i = 0; i < 24; i++)
        buf[196 + i] = (uint8_t)(0xc0 + i);

    struct Mwx7925RxdGroupInfo g;
    memset(&g, 0, sizeof(g));
    assert(!mwx7925ParseRxdGroups(buf, 31, &g));
    assert(!mwx7925ParseRxdGroups(0, 220, &g));
    assert(!mwx7925ParseRxdGroups(buf, 220, 0));
    assert(mwx7925ParseRxdGroups(buf, 220, &g));

    assert(g.length == 220 && g.pktFlag == 0x0a && g.pktType == 2);
    assert(g.swPktType == 0x101a && g.ethTypeOffset == 0x1a);
    assert(g.payloadFormat == 1);
    assert(g.wlanIdx == 0x123);
    assert(g.group1 && g.group2 && g.group3 && g.group4 && g.group5);
    assert(g.keyId == 2 && g.bandIdx == 1);
    assert(g.cm && !g.clm && g.icvErr && !g.tkipMicErr && !g.sppEn &&
           !g.addOm && g.secDone);
    assert(g.hdrTrans && g.removePad == 2 && g.secMode == 5);
    assert(g.bssid == 0x15 && g.macHdrLen == 24);
    assert(!g.muBar && !g.swBit && !g.amsduErr && !g.maxLenError &&
           !g.hdrTransError && !g.intFrame && !g.frag && !g.nullFrame &&
           !g.ndata && !g.nonAmpdu && !g.bfReport);
    assert(g.rxvSeq == 0xab && g.chFreq == 149 && g.addrType == 1 &&
           g.unicast && !g.fcsErr);
    assert(g.htcVld && g.beaconMc && g.beaconUc && g.coAnt &&
           g.ipSum && g.udpTcpSum && g.vlan2eth);

    assert(g.hasGroup4 && g.frameControl == 0x0088 &&
           g.seqCtrl == 0x1234 && g.qosCtrl == 5);
    assert(g.hasGroup1);
    uint8_t exiv[6] = {0x5f, 0x5e, 0x5d, 0x5c, 0x5b, 0x5a};
    assert(memcmp(g.iv, exiv, 6) == 0);
    assert(g.hasGroup2 && g.timestamp == 0x12345678u && g.ampduDetails);
    assert(g.hasGroup3 && g.prxv0 == 0x188bu && g.prxv2 == 0x0540222au &&
           g.prxv3 == 0x78aa9c8eu);
    assert(g.txRateIdx == 11 && g.nss == 2 && g.txbf && g.ldpc);
    assert(g.stbc == 1 && g.shortGi == 1 && g.txMode == 4 &&
           g.dcm && g.frameMode == 2 && g.heRuAlloc == 0x15);
    assert(g.rcpi[0] == 0x8e && g.rcpi[1] == 0x9c &&
           g.rcpi[2] == 0xaa && g.rcpi[3] == 0x78);
    assert(g.rssi[0] == -39 && g.rssi[1] == -32 &&
           g.rssi[2] == -25 && g.rssi[3] == -50);
    assert(g.hasGroup5 && g.group5Offset == 96);
    assert(g.headerGap == 196);
    assert(memcmp(buf + g.headerGap, buf + 196, 24) == 0);

    // Minimal 32-byte RXD, no groups, no padding.
    uint8_t minb[32];
    memset(minb, 0, sizeof(minb));
    assert(mwx7925ParseRxdGroups(minb, sizeof(minb), &g));
    assert(!g.group1 && !g.group2 && !g.group3 && !g.group4 && !g.group5);
    assert(g.headerGap == 32 && !g.hasGroup3 && !g.hasGroup5);

    // G4+G1+G2+G3 without G5: gap = 32 + 64 = 96.
    uint8_t nog5[96];
    memset(nog5, 0, sizeof(nog5));
    mwx7925PutLe32(nog5 + 4, (1u << 16) | (1u << 17) | (1u << 18) |
                               (1u << 19));
    assert(mwx7925ParseRxdGroups(nog5, sizeof(nog5), &g));
    assert(g.hasGroup4 && g.hasGroup1 && g.hasGroup2 && g.hasGroup3);
    assert(!g.hasGroup5 && g.headerGap == 96);
    assert(g.ampduDetails); // nonAmpdu bit clear

    // nonAmpdu set -> ampduDetails false.
    mwx7925PutLe32(nog5 + 8, MWX7925_RXD2_NON_AMPDU);
    assert(mwx7925ParseRxdGroups(nog5, sizeof(nog5), &g));
    assert(!g.ampduDetails);

    // G5 bit without G3 is not counted/skipped.
    uint8_t g5only[32];
    memset(g5only, 0, sizeof(g5only));
    mwx7925PutLe32(g5only + 4, 1u << 20);
    assert(mwx7925ParseRxdGroups(g5only, sizeof(g5only), &g));
    assert(g.group5 && !g.hasGroup5 && g.headerGap == 32);

    // Group 3 + Group 5 requires 32 + 4*16 + 96 = 192 bytes.
    uint8_t truncated[192];
    memset(truncated, 0, sizeof(truncated));
    mwx7925PutLe32(truncated + 4, (1u << 16) | (1u << 17) | (1u << 18) |
                                   (1u << 19) | (1u << 20));
    assert(!mwx7925ParseRxdGroups(truncated, 191, &g));
    assert(mwx7925ParseRxdGroups(truncated, 192, &g));
    assert(g.hasGroup5 && g.group5Offset == 96 && g.headerGap == 192);

    // Truncated group 4.
    uint8_t g4short[48];
    memset(g4short, 0, sizeof(g4short));
    mwx7925PutLe32(g4short + 4, 1u << 19);
    assert(!mwx7925ParseRxdGroups(g4short, 40, &g));
    assert(mwx7925ParseRxdGroups(g4short, 48, &g));
    assert(g.hasGroup4 && g.headerGap == 48);

    // removePad padding counts toward gap and bounds check.
    uint8_t padbuf[38];
    memset(padbuf, 0, sizeof(padbuf));
    mwx7925PutLe32(padbuf + 8, 3u << 13);
    assert(!mwx7925ParseRxdGroups(padbuf, 37, &g));
    assert(mwx7925ParseRxdGroups(padbuf, 38, &g));
    assert(g.removePad == 3 && g.headerGap == 38);

    // P10-4g: payload_format constants match Linux (first=3, mid=2, last=1).
    assert(MWX7925_RXD4_FIRST_AMSDU_FRAME == 3u);
    assert(MWX7925_RXD4_MID_AMSDU_FRAME == 2u);
    assert(MWX7925_RXD4_LAST_AMSDU_FRAME == 1u);

    // P10-4g: hardware-decrypt predicate (SEC_MODE based, not SEC_DONE).
    struct Mwx7925RxdGroupInfo dg;
    memset(&dg, 0, sizeof(dg));
    assert(!mwx7925RxdDecrypted(&dg));
    assert(!mwx7925RxdDecrypted(0));
    dg.secMode = 4;
    assert(mwx7925RxdDecrypted(&dg));
    dg.secMode = 6;
    assert(!mwx7925RxdDecrypted(&dg));
    dg.secMode = 4;
    dg.cm = 1;
    assert(!mwx7925RxdDecrypted(&dg));
    dg.cm = 0;
    dg.clm = 1;
    assert(!mwx7925RxdDecrypted(&dg));

    // P10-4w: translated-frame RSN security predicate.
    memset(&dg, 0, sizeof(dg));
    assert(mwx7925RxdHdrTransSecOk(&dg, false));   /* open link */
    assert(!mwx7925RxdHdrTransSecOk(0, false));
    assert(!mwx7925RxdHdrTransSecOk(&dg, true));   /* plaintext on RSN */
    dg.secMode = MWX7925_RXD_SEC_CCMP;
    assert(mwx7925RxdHdrTransSecOk(&dg, true));
    dg.cm = 1;
    assert(!mwx7925RxdHdrTransSecOk(&dg, true));
    dg.cm = 0;
    dg.clm = 1;
    assert(!mwx7925RxdHdrTransSecOk(&dg, true));
    dg.clm = 0;
    dg.secMode = 2;                                  /* TKIP not accepted */
    assert(!mwx7925RxdHdrTransSecOk(&dg, true));
    dg.secMode = 6;                                  /* BIP */
    assert(!mwx7925RxdHdrTransSecOk(&dg, true));
    dg.secMode = 4;

    printf("MWX_7925_RXD_TEST_OK\n");
    return 0;
}
