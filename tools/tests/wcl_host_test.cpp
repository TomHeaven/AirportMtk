#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "kext/AirportMtk7922/WCL/WCL.hpp"

using namespace AirportWCL;

static void put16(uint8_t *p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (v >> (8 * i)) & 0xff; }

int main() {
    // MAC update planning
    uint8_t mac[6] = {0x58,0xcd,0xc9,0x21,0xe2,0x4b};
    uint8_t zero[6] = {0}, mcast[6] = {1,2,3,4,5,6}, same[6];
    memcpy(same, mac, 6);
    assert(planMacUpdate(mac, zero, 6, false) == MacUpdate::Invalid);
    assert(planMacUpdate(mac, mcast, 6, false) == MacUpdate::Invalid);
    assert(planMacUpdate(mac, same, 6, false) == MacUpdate::Unchanged);
    assert(planMacUpdate(mac, mcast, 6, false) == MacUpdate::Invalid);
    uint8_t other[6] = {0x02,0,0,0,0,1};
    assert(planMacUpdate(mac, other, 6, true) == MacUpdate::Busy);
    assert(planMacUpdate(mac, other, 6, false) == MacUpdate::Change);
    HardwareAddress ha;
    assert(copyHardwareAddress(mac, ha) && ha.version == 1 && !memcmp(ha.address, mac, 6));

    LqmBeaconUpdate bu;
    assert(!makeBeaconUpdate(0, bu));
    assert(makeBeaconUpdate(5, bu) && bu.receivedDelta == 5 && bu.beaconValid == 1);

    // Scan decode
    std::vector<uint8_t> sbuf(0x58 + 3 * 12, 0);
    put32(&sbuf[0], 0x11223344);
    put32(&sbuf[0x1c], 4);
    memcpy(&sbuf[0x20], "Home", 4);
    memcpy(&sbuf[0x14], "\xe8\x9f\x80\xe8\x73\x54", 6);
    put32(&sbuf[0x40], 2);
    put32(&sbuf[0x54], 3);
    put32(&sbuf[0x58 + 0 * 12 + 4], 36);
    put32(&sbuf[0x58 + 0 * 12 + 8], 0x0010); // 5GHz
    put32(&sbuf[0x58 + 1 * 12 + 4], 6);
    put32(&sbuf[0x58 + 1 * 12 + 8], 0x0008); // 2GHz
    put32(&sbuf[0x58 + 2 * 12 + 4], 1);
    put32(&sbuf[0x58 + 2 * 12 + 8], 0x2000); // 6GHz overlapping -> ignore
    ScanRequest sr;
    assert(decodeScan(sbuf.data(), sbuf.size(), sr));
    assert(sr.identifier == 0x11223344 && sr.type == 2 && sr.ssidLength == 4 && !memcmp(sr.ssid, "Home", 4));
    assert(!memcmp(sr.bssid, "\xe8\x9f\x80\xe8\x73\x54", 6));
    assert(scanChannelSelected(sr.channels, true, 36));
    assert(scanChannelSelected(sr.channels, true, 6));
    assert(!scanChannelSelected(sr.channels, true, 1));
    assert(!scanChannelSelected(sr.channels, true, 165));
    assert(scanChannelSelected(sr.channels, false, 165));
    // Restricted bitmap boundaries: unset high channel / out of range rejected
    assert(!scanChannelSelected(sr.channels, true, 196));
    assert(!scanChannelSelected(sr.channels, true, 197));
    assert(!scanChannelSelected(sr.channels, true, 256));
    assert(!scanChannelSelected(sr.channels, true, 0));
    // Channel 0 and band-flag mismatches are filtered during decode
    {
        std::vector<uint8_t> ebuf(0x58 + 5 * 12, 0);
        put32(&ebuf[0x40], 1); // active scan
        put32(&ebuf[0x54], 5);
        put32(&ebuf[0x58 + 0 * 12 + 4], 0);     // channel 0 -> skip
        put32(&ebuf[0x58 + 0 * 12 + 8], 0x0008);
        put32(&ebuf[0x58 + 1 * 12 + 4], 6);     // 2GHz flag ok
        put32(&ebuf[0x58 + 1 * 12 + 8], 0x0008);
        put32(&ebuf[0x58 + 2 * 12 + 4], 36);    // 2GHz flag on 5GHz chan -> skip
        put32(&ebuf[0x58 + 2 * 12 + 8], 0x0008);
        put32(&ebuf[0x58 + 3 * 12 + 4], 6);     // 5GHz flag on 2GHz chan -> skip
        put32(&ebuf[0x58 + 3 * 12 + 8], 0x0010);
        put32(&ebuf[0x58 + 4 * 12 + 4], 196);   // valid upper boundary
        put32(&ebuf[0x58 + 4 * 12 + 8], 0x0010);
        ScanRequest er;
        assert(decodeScan(ebuf.data(), ebuf.size(), er));
        assert(er.type == 1 && er.channelCount == 5);
        assert(scanChannelSelected(er.channels, true, 6));
        assert(!scanChannelSelected(er.channels, true, 0));
        assert(!scanChannelSelected(er.channels, true, 36));
        assert(scanChannelSelected(er.channels, true, 196));
        // 197 lies in the same bitmap byte as 196's high bits? 196 is byte 24
        // bit 4, 197 bit 5: 197 must remain unset.
        assert(!scanChannelSelected(er.channels, true, 197));
        // Truncated entry array, oversized count, SSID, invalid type rejected
        assert(!decodeScan(ebuf.data(), ebuf.size() - 1, er));
        assert(!decodeScan(ebuf.data(), 0x57, er));
        put32(&ebuf[0x54], 401);
        assert(!decodeScan(ebuf.data(), ebuf.size(), er));
        put32(&ebuf[0x54], 0);
        ScanRequest er0;
        assert(decodeScan(ebuf.data(), 0x58, er0) && er0.channelCount == 0);
        assert(!scanChannelSelected(er0.channels, true, 6));
        put32(&ebuf[0x1c], 33);
        assert(!decodeScan(ebuf.data(), 0x58, er0));
        put32(&ebuf[0x1c], 0);
        put32(&ebuf[0x40], 0);
        assert(!decodeScan(ebuf.data(), 0x58, er0));
        put32(&ebuf[0x40], 5);
        assert(!decodeScan(ebuf.data(), 0x58, er0));
    }
    assert(!decodeScan(sbuf.data(), 0x57, sr));
    put32(&sbuf[0x40], 0);
    assert(!decodeScan(sbuf.data(), sbuf.size(), sr));
    put32(&sbuf[0x40], 2);

    // RSN transition conversion: PSK + SAE => PSK only
    uint8_t rsn[] = {
        48, 24, 1, 0,
        0x00,0x0f,0xac,0x04,
        1,0, 0x00,0x0f,0xac,0x04,
        2,0, 0x00,0x0f,0xac,0x02, 0x00,0x0f,0xac,0x08,
        0x80,0x00
    };
    assert(validRSNOverride(rsn, sizeof(rsn)));
    std::vector<uint8_t> ies(rsn, rsn + sizeof(rsn));
    uint8_t vendor[] = {244, 4, 1, 2, 3, 4};
    ies.insert(ies.end(), vendor, vendor + sizeof(vendor));
    size_t n = selectWPA2TransitionMode(ies.data(), ies.size());
    assert(n == sizeof(rsn) - 4);
    assert(ies[0] == 48 && ies[1] == 20); // len after removing 4-byte SAE suite
    // AKM count now 1 and only PSK remains
    assert(ies[14] == 1 && ies[15] == 0);
    assert(ies[16] == 0x00 && ies[17] == 0x0f && ies[18] == 0xac && ies[19] == 0x02);
    // vendor IE 244 removed
    for (size_t i = 0; i < n; ) {
        assert(ies[i] != 244);
        if (ies[i] == 48) i += size_t(ies[i+1]) + 2;
        else break;
    }

    // Join decode
    std::vector<uint8_t> jbuf(0x218 + 18, 0);
    put32(&jbuf[0x10], 1);
    put32(&jbuf[0x14], 1u << 1);
    put32(&jbuf[0x1c], 4);
    memcpy(&jbuf[0x20], "Home", 4);
    put32(&jbuf[0x44], 32);
    put32(&jbuf[0x48], 6);
    put16(&jbuf[0x4e], 0);
    for (int i = 0; i < 32; i++) jbuf[0x50 + i] = uint8_t(i + 1);
    put16(&jbuf[0xd4], sizeof(rsn));
    memcpy(&jbuf[0xd6], rsn, sizeof(rsn));
    put32(&jbuf[0x214], 1);
    memcpy(&jbuf[0x21c], "\xe8\x9f\x80\xe8\x73\x54", 6);
    put16(&jbuf[0x228], 0xd095);
    JoinRequest jr;
    assert(decodeJoin(jbuf.data(), jbuf.size(), jr));
    assert(jr.lowerAuth == 1 && jr.upperAuth == 2 && jr.ssidLength == 4);
    assert(jr.keyLength == 32 && jr.keyCipher == 6 && jr.rsnLength == sizeof(rsn));
    assert(!memcmp(jr.bssid, "\xe8\x9f\x80\xe8\x73\x54", 6) && jr.channelSpec == 0xd095);
    assert(classifyLegacyAuth(jr) == LegacyAuth::Personal);
    jbuf[0x21c] = 1; // multicast BSSID invalid
    assert(!decodeJoin(jbuf.data(), jbuf.size(), jr));
    jbuf[0x21c] = 0xe8; jbuf[0x14] = 1; // WPA2 enterprise bit0
    put32(&jbuf[0x14], 1u << 0);
    assert(decodeJoin(jbuf.data(), jbuf.size(), jr));
    assert(classifyLegacyAuth(jr) == LegacyAuth::Enterprise);
    // validCipherKey
    assert(validCipherKey(6, 32, 0, 0, 0));
    assert(validCipherKey(7, 32, 0, 0, 8));
    assert(!validCipherKey(5, 32, 0, 0, 0));
    assert(!validCipherKey(6, 16, 0, 0, 0));
    // Extra edge cases: SAE-only must remain untouched, no-PMF transition untouched
    uint8_t rsn_sae_only[] = {
        48, 20, 1, 0,
        0x00,0x0f,0xac,0x04,
        1,0, 0x00,0x0f,0xac,0x04,
        1,0, 0x00,0x0f,0xac,0x08,
        0x80,0x00
    };
    std::vector<uint8_t> ies2(rsn_sae_only, rsn_sae_only + sizeof(rsn_sae_only));
    size_t n2 = selectWPA2TransitionMode(ies2.data(), ies2.size());
    assert(n2 == sizeof(rsn_sae_only) && !memcmp(ies2.data(), rsn_sae_only, n2));
    uint8_t rsn_nopmf[] = {
        48, 24, 1, 0,
        0x00,0x0f,0xac,0x04,
        1,0, 0x00,0x0f,0xac,0x04,
        2,0, 0x00,0x0f,0xac,0x02, 0x00,0x0f,0xac,0x08,
        0x00,0x00
    };
    std::vector<uint8_t> ies3(rsn_nopmf, rsn_nopmf + sizeof(rsn_nopmf));
    size_t n3 = selectWPA2TransitionMode(ies3.data(), ies3.size());
    assert(n3 == sizeof(rsn_nopmf) && !memcmp(ies3.data(), rsn_nopmf, n3));
    assert(validIEs(rsn, sizeof(rsn)));
    assert(!validIEs(rsn, sizeof(rsn) - 1));
    assert(probeChannel(true, false, false) && !probeChannel(true, true, false) &&
           !probeChannel(true, false, true) && !probeChannel(false, false, false));
    ScanTiming st = scanTiming(0, true, true);
    assert(st.maxOutTU == 120 && !st.fragmented && st.suspendTU == 120);
    ScanTiming st2 = scanTiming(25, true, true);
    assert(st2.fragmented && st2.maxOutTU == 44 && st2.suspendTU == 95);
    assert(scanTiming(25, false, true).maxOutTU == 0);
    printf("WCL_HOST_TEST_OK\n");
    return 0;
}
