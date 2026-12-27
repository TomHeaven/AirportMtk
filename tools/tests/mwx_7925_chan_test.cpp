#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Chan.h"

int main()
{
    static_assert(sizeof(struct Mwx7925ChanDomainHdr) == 8, "domain hdr");
    static_assert(sizeof(struct Mwx7925ChanDomainNch) == 8, "nch");
    static_assert(sizeof(struct Mwx7925ChanEntry) == 8, "entry");
    static_assert(offsetof(struct Mwx7925ChanDomainHdr, bw2g) == 4, "bw2g");
    static_assert(offsetof(struct Mwx7925ChanDomainNch, len) == 2, "nch len");
    static_assert(offsetof(struct Mwx7925ChanEntry, flags) == 4, "flags");
    static_assert(MWX7925_BSS_CHCTX_REQ_SIZE == 20, "chctx size");
    assert(MWX7925_CHAN_DOMAIN_NCH_TAG == 2);
    assert(MWX7925_CHAN_DOMAIN_CMD == 0x00020015u);
    assert(MWX7925_UNI_BSS_INFO_RLM == 2);

    // Channel domain payload: 8B hdr + 8B n_ch TLV + 6*8B channels = 64B.
    struct Mwx7925ChanDomainChan c2[2] = {{1, 0x10}, {6, 0x20}};
    struct Mwx7925ChanDomainChan c5[3] = {{36, 0x100}, {149, 0x200},
                                          {155, 0x300}};
    struct Mwx7925ChanDomainChan c6[1] = {{5, 0x400}};
    struct Mwx7925ChanDomainArgs a;
    memset(&a, 0, sizeof(a));
    a.alpha2[0] = 'U';
    a.alpha2[1] = 'S';
    a.bw2g = 0;
    a.bw5g = 3;
    a.bw6g = 3;
    a.count2g = 2;
    a.count5g = 3;
    a.count6g = 1;
    a.ch2g = c2;
    a.ch5g = c5;
    a.ch6g = c6;
    assert(mwx7925ChanDomainSize(&a) == 64);
    assert(mwx7925ChanDomainSize(0) == -1);

    uint8_t buf[80];
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925ChanDomainBuild(buf, 63, &a) == -1);
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925ChanDomainBuild(buf, sizeof(buf), &a) == 64);
    assert(buf[0] == 'U' && buf[1] == 'S' && buf[2] == 0 && buf[3] == 0);
    assert(buf[4] == 0 && buf[5] == 3 && buf[6] == 3 && buf[7] == 0);
    assert(mwx7925GetLe16(buf + 8) == 2);
    assert(mwx7925GetLe16(buf + 10) == 56);
    assert(buf[12] == 2 && buf[13] == 3 && buf[14] == 1 && buf[15] == 0);
    // 2G entries at 16, 24
    assert(mwx7925GetLe16(buf + 16) == 1 && buf[18] == 0 && buf[19] == 0);
    assert(mwx7925GetLe32(buf + 20) == 0x10u);
    assert(mwx7925GetLe16(buf + 24) == 6);
    assert(mwx7925GetLe32(buf + 28) == 0x20u);
    // 5G entries at 32, 40, 48
    assert(mwx7925GetLe16(buf + 32) == 36);
    assert(mwx7925GetLe32(buf + 36) == 0x100u);
    assert(mwx7925GetLe16(buf + 40) == 149);
    assert(mwx7925GetLe32(buf + 44) == 0x200u);
    assert(mwx7925GetLe16(buf + 48) == 155);
    assert(mwx7925GetLe32(buf + 52) == 0x300u);
    // 6G entry at 56
    assert(mwx7925GetLe16(buf + 56) == 5);
    assert(mwx7925GetLe32(buf + 60) == 0x400u);
    for (unsigned i = 64; i < 68; i++)
        assert(buf[i] == 0xcc); /* only payload bytes written */

    // Empty domain: 16-byte payload, n_ch.len = 8.
    struct Mwx7925ChanDomainArgs e;
    memset(&e, 0, sizeof(e));
    e.alpha2[0] = 'C';
    e.alpha2[1] = 'N';
    e.bw5g = 3;
    e.bw6g = 3;
    assert(mwx7925ChanDomainSize(&e) == 16);
    memset(buf, 0xcc, sizeof(buf));
    assert(mwx7925ChanDomainBuild(buf, sizeof(buf), &e) == 16);
    assert(buf[0] == 'C' && buf[1] == 'N');
    assert(mwx7925GetLe16(buf + 8) == 2);
    assert(mwx7925GetLe16(buf + 10) == 8);
    assert(buf[12] == 0 && buf[13] == 0 && buf[14] == 0);
    assert(mwx7925ChanDomainBuild(0, sizeof(buf), &e) == -1);
    assert(mwx7925ChanDomainBuild(buf, sizeof(buf), 0) == -1);

    // Invalid args: missing channel pointer / count > 255.
    struct Mwx7925ChanDomainArgs bad = a;
    bad.ch5g = 0;
    assert(mwx7925ChanDomainSize(&bad) == -1);
    bad = a;
    bad.count2g = 256;
    assert(mwx7925ChanDomainSize(&bad) == -1);

    // BSS_INFO_UPDATE RLM-only chctx payload (20 bytes).
    struct Mwx7925BssChctxArgs cx;
    memset(&cx, 0, sizeof(cx));
    cx.bssIdx = 1;
    cx.controlChannel = 149;
    cx.centerChan = 155;
    cx.centerChan2 = 0;
    cx.bw = MWX7925_BSS_BW_80MHZ;
    cx.txStreams = 2;
    cx.rxStreams = 2;
    cx.htOpInfo = 4;
    cx.band = 2;
    memset(buf, 0xcc, 32);
    assert(mwx7925BssBuildChctx(buf, 19, &cx) == -1);
    memset(buf, 0xcc, 32);
    assert(mwx7925BssBuildChctx(buf, 32, &cx) == 20);
    assert(buf[0] == 1 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);
    assert(mwx7925GetLe16(buf + 4) == 2);   /* UNI_BSS_INFO_RLM */
    assert(mwx7925GetLe16(buf + 6) == 16);
    assert(buf[8] == 149 && buf[9] == 155 && buf[10] == 0 && buf[11] == 2);
    assert(buf[12] == 2 && buf[13] == 2 && buf[14] == 4);
    assert(buf[15] == 1);   /* SCA: control < center */
    assert(buf[16] == 2);
    assert(buf[17] == 0 && buf[18] == 0 && buf[19] == 0);
    assert(buf[20] == 0xcc);
    // SCB and equal-channel SCO cases + 2.4G band.
    cx.controlChannel = 157;
    cx.centerChan = 155;
    cx.bw = MWX7925_BSS_BW_40MHZ;
    cx.htOpInfo = 0;
    assert(mwx7925BssBuildChctx(buf, 32, &cx) == 20);
    assert(buf[15] == 3);
    cx.controlChannel = 6;
    cx.centerChan = 6;
    cx.band = 1;
    cx.bw = MWX7925_BSS_BW_20MHZ;
    assert(mwx7925BssBuildChctx(buf, 32, &cx) == 20);
    assert(buf[8] == 6 && buf[9] == 6 && buf[15] == 0 && buf[16] == 1);
    assert(mwx7925BssBuildChctx(0, 32, &cx) == -1);
    assert(mwx7925BssBuildChctx(buf, 32, 0) == -1);

    printf("MWX_7925_CHAN_TEST_OK\n");
    return 0;
}
