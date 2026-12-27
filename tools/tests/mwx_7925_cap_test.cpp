#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Cap.h"

static uint32_t putTlv(uint8_t *p, uint16_t tag, const uint8_t *data,
                       uint16_t dataLen)
{
    mwx7925PutLe16(p, tag);
    mwx7925PutLe16(p + 2, (uint16_t)(4u + dataLen));
    if (dataLen)
        memcpy(p + 4, data, dataLen);
    return 4u + dataLen;
}

int main()
{
    static_assert(sizeof(struct Mwx7925CapHdr) == 4, "cap hdr");
    static_assert(sizeof(struct Mwx7925CapTlvHdr) == 4, "cap tlv hdr");
    static_assert(sizeof(struct Mwx7925NicCapPhy) == 13, "phy cap");
    static_assert(sizeof(struct Mwx7925NicCapEml) == 12, "eml cap");
    static_assert(offsetof(struct Mwx7925NicCapPhy, hwPath) == 10, "hw_path");
    static_assert(offsetof(struct Mwx7925NicCapEml, emlCap) == 4, "eml_cap");
    assert(MWX7925_NIC_CAP_MAC_ADDR == 7 && MWX7925_NIC_CAP_PHY == 8 &&
           MWX7925_NIC_CAP_6G == 0x18 && MWX7925_NIC_CAP_CHIP_CAP == 0x20 &&
           MWX7925_NIC_CAP_EML_CAP == 0x22);

    // Antenna mask helper.
    assert(mwx7925NicCapAntennaMask(0) == 0);
    assert(mwx7925NicCapAntennaMask(1) == 1);
    assert(mwx7925NicCapAntennaMask(2) == 3);
    assert(mwx7925NicCapAntennaMask(4) == 0x0f);
    assert(mwx7925NicCapAntennaMask(8) == 0xff);

    // Request payload helper.
    uint8_t req[8];
    memset(req, 0xcc, sizeof(req));
    mwx7925CapFillNicCapaReq(req);
    assert(mwx7925GetLe32(req) == 0);
    assert(mwx7925GetLe16(req + 4) == 3);
    assert(mwx7925GetLe16(req + 6) == 4);

    // Full response with 6 TLVs (6G, MAC, PHY, CHIP_CAP, EML_CAP, unknown).
    uint8_t buf[96];
    memset(buf, 0, sizeof(buf));
    mwx7925PutLe16(buf, 6);
    uint32_t off = 4;
    uint8_t d6g[1] = {1};
    off += putTlv(buf + off, MWX7925_NIC_CAP_6G, d6g, 1);
    uint8_t mac[6] = {0x58, 0xcd, 0xc9, 0x21, 0xe2, 0x4b};
    off += putTlv(buf + off, MWX7925_NIC_CAP_MAC_ADDR, mac, 6);
    uint8_t phy[13] = {1, 1, 1, 2, 2, 0, 1, 1, 0, 0, 3, 1, 0};
    off += putTlv(buf + off, MWX7925_NIC_CAP_PHY, phy, 13);
    uint8_t chip[8];
    mwx7925PutLe32(chip, 0x89abcdefu);
    mwx7925PutLe32(chip + 4, 0x01234567u);
    off += putTlv(buf + off, MWX7925_NIC_CAP_CHIP_CAP, chip, 8);
    uint8_t eml[12];
    memset(eml, 0, sizeof(eml));
    mwx7925PutLe16(eml + 4, 0x1234);
    off += putTlv(buf + off, MWX7925_NIC_CAP_EML_CAP, eml, 12);
    uint8_t unk[4] = {9, 8, 7, 6};
    off += putTlv(buf + off, 0x55, unk, 4);
    assert(off == 72);

    struct Mwx7925NicCapInfo ci;
    memset(&ci, 0, sizeof(ci));
    assert(mwx7925ParseNicCap(buf, 3, &ci) == false);
    assert(mwx7925ParseNicCap(buf, off, &ci) == true);
    assert(ci.tlvCount == 6 && !ci.truncated);
    assert(ci.has6g && ci.sixG == 1);
    assert(ci.hasMacAddr && memcmp(ci.macAddr, mac, 6) == 0);
    assert(ci.hasPhy && ci.ht == 1 && ci.vht == 1 && ci.band5g == 1 &&
           ci.maxBw == 2 && ci.nss == 2 && ci.dbdc == 0 &&
           ci.txLdpc == 1 && ci.rxLdpc == 1 && ci.txStbc == 0 &&
           ci.rxStbc == 0 && ci.hwPath == 3 && ci.he == 1 && ci.eht == 0);
    assert(ci.antennaMask == 3);
    assert(ci.hasChipCap && ci.chipCap == 0x0123456789abcdefULL);
    assert(ci.hasEmlCap && ci.emlCap == 0x1234);

    // 6G present with value 0.
    uint8_t b0[16];
    memset(b0, 0, sizeof(b0));
    mwx7925PutLe16(b0, 1);
    uint8_t z = 0;
    putTlv(b0 + 4, MWX7925_NIC_CAP_6G, &z, 1);
    assert(mwx7925ParseNicCap(b0, 9, &ci));
    assert(ci.has6g && ci.sixG == 0 && ci.tlvCount == 1 && !ci.truncated);

    // PHY with only 11 bytes: he/eht default 0.
    uint8_t bp[64];
    memset(bp, 0, sizeof(bp));
    mwx7925PutLe16(bp, 1);
    phy[11] = 1; // would be he if 12 bytes were present
    putTlv(bp + 4, MWX7925_NIC_CAP_PHY, phy, 11);
    assert(mwx7925ParseNicCap(bp, 4 + 4 + 11, &ci));
    assert(ci.hasPhy && ci.hwPath == 3 && ci.nss == 2 &&
           ci.antennaMask == 3 && ci.he == 0 && ci.eht == 0);
    // PHY with 10 bytes ignored.
    putTlv(bp + 4, MWX7925_NIC_CAP_PHY, phy, 10);
    assert(mwx7925ParseNicCap(bp, 4 + 4 + 10, &ci));
    assert(!ci.hasPhy && ci.tlvCount == 1 && !ci.truncated);

    // Short MAC/CHIP/EML/6G payloads are ignored (no field set).
    memset(bp, 0, sizeof(bp));
    mwx7925PutLe16(bp, 4);
    uint32_t o2 = 4;
    o2 += putTlv(bp + o2, MWX7925_NIC_CAP_MAC_ADDR, mac, 5);
    uint8_t short7[7] = {1, 2, 3, 4, 5, 6, 7};
    o2 += putTlv(bp + o2, MWX7925_NIC_CAP_CHIP_CAP, short7, 7);
    uint8_t short5[5] = {0, 0, 0, 0, 0};
    o2 += putTlv(bp + o2, MWX7925_NIC_CAP_EML_CAP, short5, 5);
    o2 += putTlv(bp + o2, MWX7925_NIC_CAP_6G, 0, 0);
    assert(mwx7925ParseNicCap(bp, o2, &ci));
    assert(!ci.hasMacAddr && !ci.hasChipCap && !ci.hasEmlCap && !ci.has6g);
    assert(ci.tlvCount == 4 && !ci.truncated);

    // Header says 2 TLVs but only 1 present -> truncated flag.
    uint8_t bt[32];
    memset(bt, 0, sizeof(bt));
    mwx7925PutLe16(bt, 2);
    uint32_t one = putTlv(bt + 4, MWX7925_NIC_CAP_MAC_ADDR, mac, 6);
    assert(mwx7925ParseNicCap(bt, 4 + one, &ci));
    assert(ci.hasMacAddr && ci.tlvCount == 1 && ci.truncated);

    // Malformed TLV length (<4 or >remaining) stops, keeps prior fields.
    uint8_t bad[32];
    memset(bad, 0, sizeof(bad));
    mwx7925PutLe16(bad, 2);
    uint32_t bl = putTlv(bad + 4, MWX7925_NIC_CAP_MAC_ADDR, mac, 6);
    mwx7925PutLe16(bad + 4 + bl, MWX7925_NIC_CAP_PHY);
    mwx7925PutLe16(bad + 4 + bl + 2, 3); // len < 4
    assert(mwx7925ParseNicCap(bad, 4 + bl + 4, &ci));
    assert(ci.hasMacAddr && ci.tlvCount == 1 && ci.truncated);
    mwx7925PutLe16(bad + 4 + bl + 2, 100); // len > remaining
    assert(mwx7925ParseNicCap(bad, 4 + bl + 4, &ci));
    assert(ci.hasMacAddr && ci.tlvCount == 1 && ci.truncated);

    // Extra trailing bytes beyond n_element are ignored.
    uint8_t extra[24];
    memset(extra, 0, sizeof(extra));
    mwx7925PutLe16(extra, 1);
    one = putTlv(extra + 4, MWX7925_NIC_CAP_MAC_ADDR, mac, 6);
    memset(extra + 4 + one, 0xaa, 4);
    assert(mwx7925ParseNicCap(extra, 4 + one + 4, &ci));
    assert(ci.hasMacAddr && ci.tlvCount == 1 && !ci.truncated);

    assert(!mwx7925ParseNicCap(0, 8, &ci));
    assert(!mwx7925ParseNicCap(buf, off, 0));

    printf("MWX_7925_CAP_TEST_OK\n");
    return 0;
}
