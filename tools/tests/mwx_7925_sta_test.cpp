#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Sta.h"

int main()
{
    static_assert(sizeof(struct Mwx7925StaReqHdr) == 8, "sta req hdr");
    static_assert(sizeof(struct Mwx7925StaBasicTlv) == 20, "sta basic");
    static_assert(sizeof(struct Mwx7925StaPhyTlv) == 12, "sta phy");
    static_assert(sizeof(struct Mwx7925StaHtTlv) == 8, "sta ht");
    static_assert(sizeof(struct Mwx7925StaVhtTlv) == 16, "sta vht");
    static_assert(sizeof(struct Mwx7925StaRaInfoTlv) == 16, "sta ra");
    static_assert(sizeof(struct Mwx7925StaStateV2Tlv) == 16, "sta state v2");
    static_assert(sizeof(struct Mwx7925StaHdrTransTlv) == 8, "sta hdr trans");
    static_assert(sizeof(struct Mwx7925StaBaUniTlv) == 16, "sta ba uni");
    static_assert(sizeof(struct Mwx7925StaSecUniTlv) == 68, "sta key v3");
    static_assert(sizeof(struct Mwx7925StaRecWtblTlv) == 12, "sta wtbl");
    static_assert(sizeof(struct Mwx7925WtblGenericTlv) == 20, "wtbl gen");
    static_assert(sizeof(struct Mwx7925WtblRxTlv) == 12, "wtbl rx");
    static_assert(sizeof(struct Mwx7925WtblHtTlv) == 12, "wtbl ht");
    static_assert(sizeof(struct Mwx7925WtblVhtTlv) == 12, "wtbl vht");
    static_assert(sizeof(struct Mwx7925WtblHdrTransTlv) == 8, "wtbl hdr");
    static_assert(sizeof(struct Mwx7925WtblSmpsTlv) == 8, "wtbl smps");
    static_assert(sizeof(struct Mwx7925WtblBaTlv) == 28, "wtbl ba");

    static_assert(offsetof(struct Mwx7925StaBasicTlv, connType) == 4, "basic ct");
    static_assert(offsetof(struct Mwx7925StaBasicTlv, peerAddr) == 12, "basic peer");
    static_assert(offsetof(struct Mwx7925StaBasicTlv, extraInfo) == 18, "basic extra");
    static_assert(offsetof(struct Mwx7925StaPhyTlv, maxAmpduLen) == 10, "phy max");
    static_assert(offsetof(struct Mwx7925StaStateV2Tlv, flags) == 8, "state flags");
    static_assert(offsetof(struct Mwx7925StaStateV2Tlv, vhtOpmode) == 12, "vht op");
    static_assert(offsetof(struct Mwx7925StaSecUniTlv, peerAddr) == 8, "sec peer");
    static_assert(offsetof(struct Mwx7925StaSecUniTlv, cipherId) == 15, "sec cipher");
    static_assert(offsetof(struct Mwx7925StaSecUniTlv, key) == 20, "sec key");
    static_assert(offsetof(struct Mwx7925StaSecUniTlv, keyRsc) == 52, "sec rsc");
    static_assert(offsetof(struct Mwx7925StaRecWtblTlv, tlvNum) == 6, "wtbl num");
    static_assert(offsetof(struct Mwx7925WtblGenericTlv, peerAddr) == 4, "wg peer");
    static_assert(offsetof(struct Mwx7925WtblGenericTlv, partialAid) == 16, "wg aid");
    static_assert(offsetof(struct Mwx7925WtblBaTlv, peerAddr) == 14, "wba peer");
    static_assert(offsetof(struct Mwx7925WtblBaTlv, rstBaTid) == 20, "wba rst");

    assert(MWX7925_STA_REC_BASIC == 0x00 && MWX7925_STA_REC_RA == 0x01 &&
           MWX7925_STA_REC_STATE == 0x07 && MWX7925_STA_REC_HT == 0x09 &&
           MWX7925_STA_REC_VHT == 0x0a && MWX7925_STA_REC_WTBL == 0x0d &&
           MWX7925_STA_REC_PHY == 0x15 && MWX7925_STA_REC_KEY_V3 == 0x27 &&
           MWX7925_STA_REC_HDR_TRANS == 0x2b);
    assert(MWX7925_WTBL_GENERIC == 0 && MWX7925_WTBL_RX == 1 &&
           MWX7925_WTBL_HT == 2 && MWX7925_WTBL_VHT == 3 &&
           MWX7925_WTBL_HDR_TRANS == 6 && MWX7925_WTBL_BA == 8 &&
           MWX7925_WTBL_SMPS == 13);
    assert(MWX7925_STA_CONN_TYPE_INFRA_AP == 0x00010002u &&
           MWX7925_STA_CONN_TYPE_INFRA_BC == 0x00010020u);
    assert(MWX7925_BA_TYPE_ORIGINATOR == 1 &&
           MWX7925_BA_TYPE_RECIPIENT == 2);

    // Generic TLV buffer behavior.
    uint8_t small[16];
    struct Mwx7925TlvBuf sb;
    mwx7925TlvBufInit(&sb, small, sizeof(small));
    assert(mwx7925TlvBufAdd(&sb, 7, 16) != 0);
    assert(sb.used == 16 && sb.count == 1 && !sb.overflow);
    assert(mwx7925TlvBufAdd(&sb, 8, 8) == 0);
    assert(sb.overflow && sb.used == 16 && sb.count == 1);
    assert(mwx7925TlvBufAdd(&sb, 8, 8) == 0);
    mwx7925TlvBufInit(&sb, small, sizeof(small));
    assert(mwx7925TlvBufAdd(&sb, 7, 3) == 0 && sb.overflow);

    // Build a complete STA_REC_UPDATE payload:
    // hdr(8) + BASIC + PHY + HT + VHT + RA + STATE_V2 + HDR_TRANS +
    // WTBL(outer+7 nested) + KEY_V3 = 284 bytes, 9 top-level TLVs.
    uint8_t payload[300];
    memset(payload, 0, sizeof(payload));
    struct Mwx7925TlvBuf tb;
    mwx7925TlvBufInit(&tb, payload + 8, sizeof(payload) - 8);

    uint8_t ap[6] = {0xe8, 0x9f, 0x80, 0xe8, 0x73, 0x54};
    uint8_t sta[6] = {0x02, 0x54, 0x0b, 0xfd, 0x77, 0xe1};
    struct Mwx7925StaBasicArgs ba;
    memset(&ba, 0, sizeof(ba));
    ba.connType = MWX7925_STA_CONN_TYPE_INFRA_AP;
    ba.connState = MWX7925_STA_CONN_STATE_PORT_SECURE;
    ba.qos = 1;
    ba.aid = 2;
    memcpy(ba.peerAddr, ap, 6);
    ba.extraInfo = MWX7925_STA_EXTRA_INFO_VER | MWX7925_STA_EXTRA_INFO_NEW;
    assert(mwx7925StaAddBasic(&tb, &ba) == payload + 8);

    struct Mwx7925StaPhyArgs pa;
    memset(&pa, 0, sizeof(pa));
    pa.basicRate = 0x0150;
    pa.phyType = 0x31;
    pa.ampdu = 0x23;
    pa.rtsPolicy = 1;
    pa.rcpi = 0xdc;
    pa.maxAmpduLen = 7;
    assert(mwx7925StaAddPhy(&tb, &pa) == payload + 28);

    assert(mwx7925StaAddHt(&tb, 0x086f) == payload + 40);

    struct Mwx7925StaVhtArgs va;
    memset(&va, 0, sizeof(va));
    va.vhtCap = 0x33807072u;
    va.rxMcsMap = 0xfffa;
    va.txMcsMap = 0xfffa;
    va.rtsBwSig = 1;
    assert(mwx7925StaAddVht(&tb, &va) == payload + 48);

    uint8_t rxmask[10] = {0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0};
    assert(mwx7925StaAddRaInfo(&tb, MWX7925_RA_LEGACY_OFDM, rxmask) ==
           payload + 64);

    struct Mwx7925StaStateArgs sa;
    memset(&sa, 0, sizeof(sa));
    sa.state = 2;
    sa.flags = 0x12345678u;
    sa.vhtOpmode = 0x25;
    sa.action = 1;
    assert(mwx7925StaAddStateV2(&tb, &sa) == payload + 80);

    struct Mwx7925StaHdrTransArgs ha;
    ha.fromDs = 0;
    ha.toDs = 1;
    ha.disRxHdrTran = 0;
    assert(mwx7925StaAddHdrTrans(&tb, &ha) == payload + 96);

    struct Mwx7925WtblBuilder wb;
    memset(&wb, 0, sizeof(wb));
    assert(mwx7925WtblBegin(&wb, &tb, 0x123, MWX7925_WTBL_RESET_AND_SET));
    struct Mwx7925WtblGenericArgs ga;
    memset(&ga, 0, sizeof(ga));
    memcpy(ga.peerAddr, ap, 6);
    ga.muarIdx = 2;
    ga.qos = 1;
    ga.partialAid = 2;
    assert(mwx7925WtblAddGeneric(&wb, &ga) == payload + 116);
    assert(mwx7925WtblAddRx(&wb, 0x11, 1, 1, 1) == payload + 136);
    assert(mwx7925WtblAddHdrTrans(&wb, 1, 0, 1) == payload + 148);
    assert(mwx7925WtblAddHt(&wb, 1, 0, 3, 0) == payload + 156);
    assert(mwx7925WtblAddVht(&wb, 0, 0, 1, 0) == payload + 168);
    assert(mwx7925WtblAddSmps(&wb, 0) == payload + 180);
    struct Mwx7925WtblBaArgs wba;
    memset(&wba, 0, sizeof(wba));
    wba.tid = 0;
    wba.baType = MWX7925_BA_TYPE_ORIGINATOR;
    wba.sn = 0x0123;
    wba.baEn = 1;
    wba.baWinsizeIdx = 3;
    wba.baWinsize = 64;
    wba.bandIdx = 1;
    assert(mwx7925WtblAddBa(&wb, &wba) == payload + 188);

    struct Mwx7925StaKeyArgs ka;
    memset(&ka, 0, sizeof(ka));
    ka.add = 1;
    ka.txKey = 1;
    ka.keyType = 1;
    ka.isAuthenticator = 0;
    memcpy(ka.peerAddr, ap, 6);
    ka.bssIdx = 1;
    ka.cipherId = MWX7925_CIPHER_AES_CCMP;
    ka.keyId = 0;
    ka.keyLen = 16;
    ka.wlanIdx = 0x23;
    ka.mgmtProt = 1;
    for (int i = 0; i < 16; i++)
        ka.key[i] = (uint8_t)(0x40 + i);
    assert(mwx7925StaAddKeyV3(&tb, &ka) == payload + 216);

    assert(!tb.overflow && tb.count == 9 && tb.used == 276);
    mwx7925StaFillReqHdr(payload, 1, 2, 0x123, tb.count);
    assert(payload[0] == 1 && payload[1] == 0x23);
    assert(mwx7925GetLe16(payload + 2) == 9);
    assert(payload[4] == 1 && payload[5] == 2 && payload[6] == 1 &&
           payload[7] == 0);

    // BASIC at 8..27
    assert(mwx7925GetLe16(payload + 8) == 0 && mwx7925GetLe16(payload + 10) == 20);
    assert(mwx7925GetLe32(payload + 12) == 0x00010002u);
    assert(payload[16] == 2 && payload[17] == 1);
    assert(mwx7925GetLe16(payload + 18) == 2);
    assert(memcmp(payload + 20, ap, 6) == 0);
    assert(mwx7925GetLe16(payload + 26) == 3);
    // PHY at 28..39
    assert(mwx7925GetLe16(payload + 28) == 0x15 &&
           mwx7925GetLe16(payload + 30) == 12);
    assert(mwx7925GetLe16(payload + 32) == 0x0150);
    assert(payload[34] == 0x31 && payload[35] == 0x23 &&
           payload[36] == 1 && payload[37] == 0xdc && payload[38] == 7);
    // HT at 40..47
    assert(mwx7925GetLe16(payload + 40) == 9 && mwx7925GetLe16(payload + 42) == 8);
    assert(mwx7925GetLe16(payload + 44) == 0x086f);
    // VHT at 48..63
    assert(mwx7925GetLe16(payload + 48) == 10 &&
           mwx7925GetLe16(payload + 50) == 16);
    assert(mwx7925GetLe32(payload + 52) == 0x33807072u);
    assert(mwx7925GetLe16(payload + 56) == 0xfffa &&
           mwx7925GetLe16(payload + 58) == 0xfffa && payload[60] == 1);
    // RA at 64..79
    assert(mwx7925GetLe16(payload + 64) == 1 && mwx7925GetLe16(payload + 66) == 16);
    assert(mwx7925GetLe16(payload + 68) == 0x3fc0);
    assert(memcmp(payload + 70, rxmask, 10) == 0);
    // STATE_V2 at 80..95
    assert(mwx7925GetLe16(payload + 80) == 7 && mwx7925GetLe16(payload + 82) == 16);
    assert(payload[84] == 2);
    assert(mwx7925GetLe32(payload + 88) == 0x12345678u);
    assert(payload[92] == 0x25 && payload[93] == 1);
    // HDR_TRANS at 96..103
    assert(mwx7925GetLe16(payload + 96) == 0x2b &&
           mwx7925GetLe16(payload + 98) == 8);
    assert(payload[100] == 0 && payload[101] == 1 && payload[102] == 0);
    // WTBL outer at 104..215
    assert(mwx7925GetLe16(payload + 104) == 0x0d &&
           mwx7925GetLe16(payload + 106) == 112);
    assert(payload[108] == 0x23 && payload[109] == 1);
    assert(mwx7925GetLe16(payload + 110) == 7);
    assert(payload[112] == 1 && payload[113] == 0);
    // nested GENERIC 116..135
    assert(mwx7925GetLe16(payload + 116) == 0 &&
           mwx7925GetLe16(payload + 118) == 20);
    assert(memcmp(payload + 120, ap, 6) == 0);
    assert(payload[126] == 2 && payload[129] == 1);
    assert(mwx7925GetLe16(payload + 132) == 2);
    // nested RX 136..147
    assert(mwx7925GetLe16(payload + 136) == 1 &&
           mwx7925GetLe16(payload + 138) == 12);
    assert(payload[140] == 0x11 && payload[141] == 1 &&
           payload[142] == 1 && payload[143] == 1);
    // nested HDR_TRANS 148..155
    assert(mwx7925GetLe16(payload + 148) == 6 &&
           mwx7925GetLe16(payload + 150) == 8);
    assert(payload[152] == 1 && payload[153] == 0 && payload[154] == 1);
    // nested HT 156..167
    assert(mwx7925GetLe16(payload + 156) == 2 &&
           mwx7925GetLe16(payload + 158) == 12);
    assert(payload[160] == 1 && payload[161] == 0 &&
           payload[162] == 3 && payload[163] == 0);
    // nested VHT 168..179
    assert(mwx7925GetLe16(payload + 168) == 3 &&
           mwx7925GetLe16(payload + 170) == 12);
    assert(payload[172] == 0 && payload[173] == 0 &&
           payload[174] == 1 && payload[175] == 0);
    // nested SMPS 180..187
    assert(mwx7925GetLe16(payload + 180) == 13 &&
           mwx7925GetLe16(payload + 182) == 8 && payload[184] == 0);
    // nested BA 188..215
    assert(mwx7925GetLe16(payload + 188) == 8 &&
           mwx7925GetLe16(payload + 190) == 28);
    assert(payload[192] == 0 && payload[193] == 1);
    assert(mwx7925GetLe16(payload + 196) == 0x0123);
    assert(payload[198] == 1 && payload[199] == 3);
    assert(mwx7925GetLe16(payload + 200) == 64);
    assert(payload[211] == 1);
    // KEY_V3 at 216..283
    assert(mwx7925GetLe16(payload + 216) == 0x27 &&
           mwx7925GetLe16(payload + 218) == 68);
    assert(payload[220] == 1 && payload[221] == 1 &&
           payload[222] == 1 && payload[223] == 0);
    assert(memcmp(payload + 224, ap, 6) == 0);
    assert(payload[230] == 1 && payload[231] == MWX7925_CIPHER_AES_CCMP);
    assert(payload[232] == 0 && payload[233] == 16 &&
           payload[234] == 0x23 && payload[235] == 1);
    assert(memcmp(payload + 236, ka.key, 32) == 0);
    for (int i = 0; i < 16; i++)
        assert(payload[268 + i] == 0);

    // Wrap into a UNI STA_REC_UPDATE message with 48-byte TXD.
    uint8_t msg[400];
    memset(msg, 0xcc, sizeof(msg));
    mwx7925McuFillUniTxd(msg, MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, 284, 5);
    memcpy(msg + 48, payload, 284);
    assert(mwx7925GetLe32(msg + 0) == 0x4100014cu); /* 48+284=332 */
    assert(mwx7925GetLe32(msg + 4) == 0x00004000u);
    assert(mwx7925GetLe16(msg + 32) == 300u);       /* 284 + 16 */
    assert(mwx7925GetLe16(msg + 34) == 0x03u);      /* STA_REC_UPDATE */
    assert(msg[37] == 0xa0 && msg[39] == 5 && msg[42] == 0 && msg[43] == 7);

    // WTBL nested overflow propagates without corrupting outer.
    uint8_t tiny[32];
    memset(tiny, 0, sizeof(tiny));
    struct Mwx7925TlvBuf tb2;
    mwx7925TlvBufInit(&tb2, tiny, sizeof(tiny));
    struct Mwx7925WtblBuilder wb2;
    assert(mwx7925WtblBegin(&wb2, &tb2, 1, MWX7925_WTBL_SET));
    assert(tb2.used == 12 && tb2.count == 1);
    assert(mwx7925WtblAddGeneric(&wb2, &ga) == tiny + 12);
    assert(tb2.used == 32 && mwx7925GetLe16(tiny + 2) == 32 &&
           mwx7925GetLe16(tiny + 6) == 1);
    assert(mwx7925WtblAddRx(&wb2, 0, 1, 1, 1) == 0);
    assert(tb2.overflow && mwx7925GetLe16(tiny + 2) == 32 &&
           mwx7925GetLe16(tiny + 6) == 1);

        /* P10-4s: AP rateset -> STA_REC_PHY basic_rate / STA_REC_RA legacy. */
    {
        uint16_t br = 0, lr = 0;
        mwx7925StaApRates(0, 0, false, &br, &lr);
        assert(br == 0x15 && lr == 0x3fc0);
        mwx7925StaApRates(0, 0, true, &br, &lr);
        assert(br == 0x15f && lr == 0x3fcf);
        /* Typical AP: 1/2/5.5/11 basic + 6..54 (6/12/24 basic). */
        static const uint8_t full[12] = {
            0x82, 0x84, 0x8b, 0x96, 0x8c, 0x12, 0x98, 0x24,
            0xb0, 0x48, 0x60, 0x6c
        };
        mwx7925StaApRates(full, 12, false, &br, &lr);
        assert(br == 0x15 && lr == 0x3fc0);
        mwx7925StaApRates(full, 12, true, &br, &lr);
        assert(br == 0x15f && lr == 0x3fcf);
        /* Subset: 6(basic), 9, 36; no CCK. */
        static const uint8_t sub[3] = { 0x8c, 0x12, 0x48 };
        mwx7925StaApRates(sub, 3, false, &br, &lr);
        assert(br == 0x01 && lr == 0x8c0);
        mwx7925StaApRates(sub, 3, true, &br, &lr);
        assert(br == 0x10 && lr == 0x8c0);
        /* P10-4s: MT7925 vht_opmode stores rx_nss (not nss-1) << 4 and
         * rx_nss is the highest supported stream in the AP map, capped by
         * the local NIC. */
        assert(mwx7925StaVhtOpmode(0, 1) == 0x10);
        assert(mwx7925StaVhtOpmode(0, 2) == 0x20);
        assert(mwx7925StaVhtOpmode(2, 2) == 0x22);
        assert(mwx7925StaVhtOpmode(3, 2) == 0x23);
        assert(mwx7925StaVhtNss(0xfffa, 2) == 2);   /* 2SS MCS0-9 */
        assert(mwx7925StaVhtNss(0xfffe, 2) == 1);   /* 1SS */
        assert(mwx7925StaVhtNss(0x0000, 2) == 2);   /* all 8 fields allowed */
        assert(mwx7925StaVhtNss(0x0000, 1) == 1);   /* capped to NIC 1SS */
        assert(mwx7925StaVhtNss(0xffff, 2) == 1);   /* none supported -> 1 */
        assert(mwx7925StaVhtNss(0xffea, 4) == 3);   /* 3SS fields 0..2 */
        assert(mwx7925StaVhtNss(0xffea, 2) == 2);   /* capped to NIC 2SS */
        /* Pure 802.11b rates on 2.4 GHz: CCK only. */
        static const uint8_t b11[4] = { 0x82, 0x84, 0x8b, 0x96 };
        mwx7925StaApRates(b11, 4, true, &br, &lr);
        assert(br == 0x0f && lr == 0x0f);
        mwx7925StaApRates(b11, 4, false, &br, &lr);
        assert(br == 0 && lr == 0);
    }

    /* P10-4t: STA_REC_BA (uni) TLV bytes: recipient/originator enable and
     * disable (WTL staBa: disable sends zero ssn/winsize/baEn). */
    {
        uint8_t bb[8 + 16];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaBaArgs ba;
        memset(bb, 0xaa, sizeof(bb));
        mwx7925TlvBufInit(&lb, bb + 8, sizeof(bb) - 8);
        memset(&ba, 0, sizeof(ba));
        ba.tid = 3;
        ba.baType = MWX7925_BA_TYPE_RECIPIENT;
        ba.amsdu = 1;
        ba.baEn = (uint8_t)(1u << 3);
        ba.ssn = 0x123;
        ba.winsize = 64;
        assert(mwx7925StaAddBaUni(&lb, &ba) == bb + 8);
        assert(lb.used == 16 && lb.count == 1);
        assert(mwx7925GetLe16(bb + 8) == 6);
        assert(mwx7925GetLe16(bb + 10) == 16);
        assert(bb[12] == 3 && bb[13] == 2 && bb[14] == 1 && bb[15] == 8);
        assert(bb[16] == 0x23 && bb[17] == 0x01);
        assert(bb[18] == 0x40 && bb[19] == 0x00);
        assert(bb[20] == 0 && bb[21] == 0 && bb[22] == 0 && bb[23] == 0);
        /* Originator enable. */
        mwx7925TlvBufInit(&lb, bb + 8, sizeof(bb) - 8);
        memset(&ba, 0, sizeof(ba));
        ba.tid = 0;
        ba.baType = MWX7925_BA_TYPE_ORIGINATOR;
        ba.baEn = 1;
        ba.ssn = 0x456;
        ba.winsize = 32;
        assert(mwx7925StaAddBaUni(&lb, &ba) == bb + 8);
        assert(bb[12] == 0 && bb[13] == 1 && bb[14] == 0 && bb[15] == 1);
        assert(bb[16] == 0x56 && bb[17] == 0x04);
        assert(bb[18] == 0x20 && bb[19] == 0x00);
        /* Disable: baEn/ssn/winsize/amsdu all zero. */
        mwx7925TlvBufInit(&lb, bb + 8, sizeof(bb) - 8);
        ba.baEn = 0;
        ba.ssn = 0;
        ba.winsize = 0;
        assert(mwx7925StaAddBaUni(&lb, &ba) == bb + 8);
        assert(bb[12] == 0 && bb[13] == 1 && bb[14] == 0 && bb[15] == 0);
        assert(bb[16] == 0 && bb[17] == 0 && bb[18] == 0 && bb[19] == 0);
    }

printf("MWX_7925_STA_TEST_OK\n");
    return 0;
}
