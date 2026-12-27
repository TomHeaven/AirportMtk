#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Pwr.h"

int main()
{
    assert(MWX7925_PWR_UNI_SET_POWER_LIMIT == 0x2cu);
    assert(MWX7925_PWR_FW_TYPE_CLC == 2u);
    assert(MWX7925_PWR_SKU_LEN == 449u);
    assert(MWX7925_PWR_SKU_NO_LIMIT == 127);
    assert(MWX7925_PWR_CLC_REQ_HDR_BYTES == 84u);
    assert(MWX7925_PWR_SKU_HEADER_BYTES == 52u);
    assert(MWX7925_PWR_SKU_ENTRY_BYTES == 450u);
    assert(MWX7925_PWR_SAR_RANGES == 11u);

    /* SKU builder: 2.4 GHz fills CCK+OFDM+HT+VHT+HE+EHT with gaps at 127. */
    int8_t sku[MWX7925_PWR_SKU_LEN];
    mwx7925PwrBuildSku(sku, 40, true);
    assert(sku[0] == 40 && sku[3] == 40 && sku[4] == 40 && sku[11] == 40);
    assert(sku[12] == 127 && sku[43] == 127);   /* OFDM 5-group span */
    assert(sku[44] == 40 && sku[59] == 40 && sku[60] == 40);
    assert(sku[61] == 40 && sku[70] == 40 && sku[71] == 127 && sku[72] == 127);
    assert(sku[73] == 40);          /* next VHT group starts at 73 */
    assert(sku[109] == 40 && sku[192] == 40 && sku[193] == 40);
    assert(sku[276] == 40 && sku[277] == 40 && sku[448] == 40);
    /* 5 GHz: CCK stays 127, OFDM onward filled. */
    mwx7925PwrBuildSku(sku, -5, false);
    assert(sku[0] == 127 && sku[3] == 127 && sku[4] == -5 && sku[11] == -5);
    assert(sku[12] == 127 && sku[43] == 127 && sku[44] == -5 && sku[448] == -5);

    /* SAR lookup boundaries. */
    int8_t sar[MWX7925_PWR_SAR_RANGES];
    for (int i = 0; i < 11; i++)
        sar[i] = (int8_t)(10 + i);
    assert(mwx7925PwrSarFor(sar, 2402) == 10);
    assert(mwx7925PwrSarFor(sar, 2493) == 10);   /* range end is exclusive */
    assert(mwx7925PwrSarFor(sar, 2494) == 127);
    assert(mwx7925PwrSarFor(sar, 5150) == 11);
    assert(mwx7925PwrSarFor(sar, 7130) == 127);
    assert(mwx7925PwrSarFor(0, 2437) == 127);

    /* P10-4m: country normalize/FCC/domain channels (WTLWireless). */
    {
        uint8_t cc[2];
        assert(mwx7925PwrNormalizeCountry("us", cc) && cc[0] == 'U' && cc[1] == 'S');
        assert(mwx7925PwrNormalizeCountry("cn", cc) && cc[0] == 'C' && cc[1] == 'N');
        assert(mwx7925PwrNormalizeCountry("00", cc) && cc[0] == '0' && cc[1] == '0');
        assert(mwx7925PwrNormalizeCountry("XZ", cc) && cc[0] == '0' && cc[1] == '0');
        assert(mwx7925PwrNormalizeCountry("zz", cc) && cc[0] == '0' && cc[1] == '0');
        assert(!mwx7925PwrNormalizeCountry("", cc));
        assert(!mwx7925PwrNormalizeCountry("U", cc));
        assert(!mwx7925PwrNormalizeCountry("1A", cc));
        assert(!mwx7925PwrNormalizeCountry(0, cc));
        uint8_t us[2] = { 'U', 'S' }, ca[2] = { 'C', 'A' };
        uint8_t cn[2] = { 'C', 'N' }, de[2] = { 'D', 'E' };
        uint8_t world[2] = { '0', '0' };
        assert(mwx7925PwrFccCountry(us) && mwx7925PwrFccCountry(ca));
        assert(!mwx7925PwrFccCountry(cn) && !mwx7925PwrFccCountry(de));
        assert(!mwx7925PwrFccCountry(world));
        uint8_t c2[13], f2[13], c5[25], f5[25], n2 = 0, n5 = 0;
        assert(mwx7925PwrDomainChannels(us, c2, f2, c5, f5, &n2, &n5) == 36);
        assert(n2 == 11 && n5 == 25 && c2[0] == 1 && c2[10] == 11);
        assert(f2[0] == 0 && c5[0] == 36 && f5[0] == 0);
        assert(c5[4] == 52 && f5[4] == 0x0a);
        assert(c5[20] == 149 && f5[20] == 0);
        assert(mwx7925PwrDomainChannels(cn, c2, f2, c5, f5, &n2, &n5) == 38);
        assert(n2 == 13 && n5 == 25 && c2[11] == 12 && c2[12] == 13);
        assert(f2[11] == 0x02 && f2[12] == 0x02 && f2[0] == 0);
        assert(c5[20] == 149 && f5[20] == 0x02 && f5[24] == 0x02);
        assert(f5[0] == 0 && f5[4] == 0x0a);
        assert(mwx7925PwrDomainChannels(world, c2, f2, c5, f5, &n2, &n5) == 38);
        assert(n2 == 13 && f5[20] == 0x02);
        uint8_t b = 0;
        assert(mwx7925PwrChannelAllowed(us, 6, &b) && b == 1);
        assert(mwx7925PwrChannelAllowed(us, 36, &b) && b == 2);
        assert(mwx7925PwrChannelAllowed(us, 165, &b) && b == 2);
        assert(!mwx7925PwrChannelAllowed(us, 12, &b) && b == 0);
        assert(!mwx7925PwrChannelAllowed(us, 13, &b));
        assert(!mwx7925PwrChannelAllowed(us, 38, &b));
        assert(!mwx7925PwrChannelAllowed(us, 14, &b));
        assert(mwx7925PwrChannelAllowed(cn, 12, &b) && b == 1);
        assert(mwx7925PwrChannelAllowed(cn, 13, &b) && b == 1);
        assert(mwx7925PwrChannelAllowed(cn, 149, &b) && b == 2);
        assert(mwx7925PwrChannelAllowed(world, 12, &b) && b == 1);
        assert(!mwx7925PwrChannelAllowed(world, 0, &b));
    }

    /* ACPI SAR parsing (itl_power.h parseSar): v1 dyn (5 entries) + geo v1
     * (2 bands: {pwr,offset}); dyn[4]=enable, dyn[5]=count, frp=dyn+7;
     * geo[5]=3, band=geo+17.*/
    {
        uint8_t dyn[36], geo[21];
        memset(dyn, 0, sizeof(dyn));
        memset(geo, 0, sizeof(geo));
        dyn[4] = 1;
        dyn[5] = 5;
        uint8_t frp[5] = { 10, 20, 30, 40, 50 };
        memcpy(dyn + 7, frp, 5);
        geo[5] = 3;
        uint8_t bands[4] = { 30, 2, 40, 3 };
        memcpy(geo + 17, bands, 4);
        int8_t s2[MWX7925_PWR_SAR_RANGES];
        int dv = -1, gv = -1;
        mwx7925PwrParseSar(dyn, sizeof(dyn), geo, sizeof(geo), s2, &dv, &gv);
        assert(dv == 1 && gv == 1);
        assert(s2[0] == 12);    /* 10+2, capped by 30 */
        assert(s2[1] == 23);    /* 20+3, capped by 40 */
        assert(s2[2] == 33);    /* 30+3, capped by 40 */
        assert(s2[3] == 40);    /* 40+3 -> cap 40 */
        assert(s2[4] == 40);    /* 50+3 -> cap 40 */
        assert(s2[5] == 127);   /* beyond nfrp */
        /* Disabled dyn[4] -> versions 0, all 127. */
        dyn[4] = 0;
        dv = gv = -1;
        mwx7925PwrParseSar(dyn, sizeof(dyn), geo, sizeof(geo), s2, &dv, &gv);
        assert(dv == 0 && gv == 0 && s2[0] == 127 && s2[4] == 127);
        /* v2 dynamic (asarFits accepts count 1..8 at pre=7 unit=12 nrOff=6;
         * parser still reads 11 power bytes) and v2 geo (pre=7 unit=7 nrOff=6,
         * band=geo+22). */
        uint8_t dyn2[7 + 8 * 12], geo2[7 + 3 * 7];
        memset(dyn2, 0, sizeof(dyn2));
        memset(geo2, 0, sizeof(geo2));
        dyn2[4] = 1;
        dyn2[6] = 8;
        for (int i = 0; i < 11; i++)
            dyn2[7 + 1 + i] = 20;
        geo2[6] = 3;
        uint8_t bands2[6] = { 127, 0, 127, 0, 127, 0 };
        memcpy(geo2 + 22, bands2, 6);
        dv = gv = -1;
        mwx7925PwrParseSar(dyn2, sizeof(dyn2), geo2, sizeof(geo2), s2,
                           &dv, &gv);
        assert(dv == 2 && gv == 2 && s2[0] == 20 && s2[10] == 20);
        /* Missing tables -> versions 0, all 127. */
        dv = gv = 5;
        mwx7925PwrParseSar(0, -1, 0, -1, s2, &dv, &gv);
        assert(dv == 0 && gv == 0 && s2[0] == 127 && s2[10] == 127);
    }

    /* Synthetic CLC: 48 bytes total (16B header + 32B data).
     * clc[8]=1 segment descriptor; data[4..7]=rule end=24; data[8..11]=8;
     * rule at data+16 = US/type 01 02/seg idx 1/flag 0xaa; segment at data+24. */
    uint8_t clc[48];
    memset(clc, 0, sizeof(clc));
    mwx7925PutLe32(clc + 0, sizeof(clc));
    clc[4] = 0;         /* table idx 0 */
    clc[5] = 3;         /* ver */
    clc[7] = 0;         /* encap */
    clc[8] = 1;         /* 1 segment descriptor */
    uint8_t *data = clc + 16;
    mwx7925PutLe32(data + 4, 24);        /* rule end (also seg offset) */
    mwx7925PutLe32(data + 8, 8);         /* seg size */
    uint8_t rule[8] = { 'U', 'S', 0x01, 0x02, 1, 0xaa, 0x55, 0x66 };
    memcpy(data + 16, rule, 8);
    for (int i = 0; i < 8; i++)
        data[24 + i] = (uint8_t)(0x40 + i);

    uint32_t begin = 0, end = 0, so = 0, sl = 0;
    assert(mwx7925PwrClcRuleBounds(clc, sizeof(clc), &begin, &end));
    assert(begin == 16 && end == 24);
    assert(mwx7925PwrClcSegmentBounds(clc, sizeof(clc), 1, &so, &sl));
    assert(so == 24 && sl == 8);
    assert(!mwx7925PwrClcSegmentBounds(clc, sizeof(clc), 0, &so, &sl));
    assert(!mwx7925PwrClcSegmentBounds(clc, sizeof(clc), 2, &so, &sl));
    assert(!mwx7925PwrClcRuleBounds(clc, 20, &begin, &end));
    uint8_t bad[48];
    memcpy(bad, clc, sizeof(bad));
    bad[8] = 0;
    assert(!mwx7925PwrClcRuleBounds(bad, sizeof(bad), &begin, &end));
    memcpy(bad, clc, sizeof(bad));
    mwx7925PutLe32(bad + 16 + 4, 25);   /* end-begin not 8-aligned */
    assert(!mwx7925PwrClcRuleBounds(bad, sizeof(bad), &begin, &end));
    memcpy(bad, clc, sizeof(bad));
    mwx7925PutLe32(bad + 16 + 8, 4096); /* seg > 2048 */
    assert(!mwx7925PwrClcSegmentBounds(bad, sizeof(bad), 1, &so, &sl));

    /* Table/rule finders on the synthetic record (idx 0, enc 0). */
    {
        const uint8_t *tbl = 0;
        uint32_t tblLen = 0;
        assert(mwx7925PwrClcFindTable(clc, sizeof(clc), 0, 0, &tbl, &tblLen));
        assert(tbl == clc && tblLen == sizeof(clc));
        assert(!mwx7925PwrClcFindTable(clc, sizeof(clc), 1, 0, &tbl, &tblLen));
        assert(!mwx7925PwrClcFindTable(clc, sizeof(clc), 0, 1, &tbl, &tblLen));
        uint8_t found[8];
        const uint8_t us[2] = { 'U', 'S' };
        const uint8_t de[2] = { 'D', 'E' };
        assert(mwx7925PwrClcFindRule(clc, sizeof(clc), us, found));
        assert(memcmp(found, rule, 8) == 0);
        assert(!mwx7925PwrClcFindRule(clc, sizeof(clc), de, found));
    }

    uint8_t req[128];
    int32_t rlen = mwx7925PwrBuildClcReq(req, sizeof(req), clc, sizeof(clc),
                                         rule, 1, 0);
    assert(rlen == 84 + 8);
    assert(mwx7925GetLe16(req + 4) == 3);
    assert(mwx7925GetLe16(req + 6) == (uint16_t)(rlen - 4));
    assert(req[8] == 3 && mwx7925GetLe16(req + 10) == 8);
    assert(req[12] == 0 && req[13] == 1);
    assert(req[16] == 'U' && req[17] == 'S' && req[18] == 0x01 && req[19] == 0x02);
    for (int i = 0; i < 8; i++)
        assert(req[84 + i] == (uint8_t)(0x40 + i));
    assert(mwx7925PwrBuildClcReq(req, 91, clc, sizeof(clc), rule, 1, 0) == -1);
    uint8_t badrule[8];
    memcpy(badrule, rule, 8);
    badrule[4] = 9;
    assert(mwx7925PwrBuildClcReq(req, sizeof(req), clc, sizeof(clc), badrule, 1, 0) == -1);

    /* SKU batch: 3 channels, 5 GHz, last=1. */
    uint8_t msg[52 + 3 * 450];
    const uint8_t cc[2] = { 'U', 'S' };
    const uint8_t chans[3] = { 36, 40, 44 };
    const int8_t limits[3] = { 40, 38, 127 };
    int32_t mlen = mwx7925PwrBuildSkuBatch(msg, sizeof(msg), 2, true, cc,
                                           chans, limits, 3);
    assert(mlen == 52 + 3 * 450);
    assert(mwx7925GetLe16(msg + 4) == 1);
    assert(mwx7925GetLe16(msg + 6) == (uint16_t)(mlen - 4));
    assert(msg[12] == 3 && msg[13] == 2 && msg[14] == 1);
    assert(msg[16] == 'U' && msg[17] == 'S');
    /* 5 GHz: CCK entries stay 127, OFDM (offset +4) carries the limit. */
    assert(msg[52] == 36 && (int8_t)msg[52 + 1] == 127 &&
           (int8_t)msg[52 + 1 + 4] == 40);
    assert(msg[52 + 450] == 40 && (int8_t)msg[52 + 450 + 1] == 127 &&
           (int8_t)msg[52 + 450 + 1 + 4] == 38);
    assert(msg[52 + 900] == 44 && (int8_t)msg[52 + 900 + 1] == 127 &&
           (int8_t)msg[52 + 900 + 1 + 4] == 127);
    /* 2.4 GHz: CCK entries are filled with the limit as well. */
    {
        const uint8_t ch2 = 6;
        const int8_t lim2 = 30;
        int32_t l2 = mwx7925PwrBuildSkuBatch(msg, sizeof(msg), 1, false, cc,
                                             &ch2, &lim2, 1);
        assert(l2 == 52 + 450 && msg[12] == 1 && msg[13] == 1 && msg[14] == 0);
        assert(msg[52] == 6 && (int8_t)msg[52 + 1] == 30 &&
               (int8_t)msg[52 + 1 + 3] == 30);
        assert((int8_t)msg[52 + 1 + 4] == 30 &&
               (int8_t)msg[52 + 1 + 11] == 30);
        assert((int8_t)msg[52 + 1 + 12] == 127);
    }
    assert(mwx7925PwrBuildSkuBatch(msg, sizeof(msg), 2, true, cc, chans,
                                   limits, 0) == -1);
    assert(mwx7925PwrBuildSkuBatch(msg, sizeof(msg), 2, true, cc, chans,
                                   limits, 4) == -1);
    assert(mwx7925PwrBuildSkuBatch(msg, 52 + 3 * 450 - 1, 2, true, cc, chans,
                                   limits, 3) == -1);

    printf("MWX_7925_PWR_TEST_OK\n");
    return 0;
}
