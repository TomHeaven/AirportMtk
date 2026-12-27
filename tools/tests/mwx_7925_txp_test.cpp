#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Txp.h"

static uint16_t
rdLe16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main()
{
    /* Constants / struct sizes. */
    assert(MWX7925_TXP_SIZE_DW == 8u);
    assert(MWX7925_TXP_SIZE_BYTES == 32u);
    assert(MWX7925_TXWI_TXP_SIZE_DW == 16u);
    assert(MWX7925_TXWI_TXP_SIZE_BYTES == 64u);
    assert(MWX7925_TXP_MAX_MSDU_NUM == 4u);
    assert(MWX7925_TXP_MAX_BUF_NUM == 4u);
    assert(MWX7925_TXP_PTR_NUM == 2u);
    assert(MWX7925_TXP_MSDU_ID_VALID == 0x8000u);
    assert(MWX7925_TXP_MSDU_ID_MASK == 0x7fffu);
    assert(MWX7925_TXP_LEN_MASK == 0x0fffu);
    assert(MWX7925_TXP_LEN_LAST == 0x8000u);
    assert(MWX7925_TXP_PTR0_OFF == 8u);
    assert(MWX7925_TXP_PTR_SIZE == 12u);
    assert(MWX7925_TXP_PTR1_OFF == 20u);
    assert(MWX7925_TXP_PTR_BUF0_OFF == 0u);
    assert(MWX7925_TXP_PTR_LEN0_OFF == 4u);
    assert(MWX7925_TXP_PTR_LEN1_OFF == 6u);
    assert(MWX7925_TXP_PTR_BUF1_OFF == 8u);

    /* One segment: full byte-exact layout check. */
    {
        uint8_t txp[32];
        memset(txp, 0xaa, sizeof(txp));
        struct Mwx7925TxpSeg seg = { 0x00001000ull, 64u };
        assert(mwx7925TxpBuild(0x123u, &seg, 1, txp));
        static const uint8_t exp[32] = {
            0x23, 0x81, 0, 0, 0, 0, 0, 0,          /* msdu_id[0]=0x8123 */
            0x00, 0x10, 0x00, 0x00,                /* ptr0.buf0 */
            0x40, 0x80,                            /* ptr0.len0=64|LAST */
            0x00, 0x00,                            /* ptr0.len1 */
            0x00, 0x00, 0x00, 0x00,                /* ptr0.buf1 */
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0     /* ptr1 */
        };
        assert(memcmp(txp, exp, sizeof(exp)) == 0);

        struct Mwx7925TxpInfo ti;
        memset(&ti, 0xee, sizeof(ti));
        assert(mwx7925TxpParse(txp, &ti));
        assert(ti.valid && ti.tokenId == 0x123u && ti.nseg == 1u);
        assert(ti.addr[0] == 0x1000u && ti.len[0] == 64u && ti.last[0]);
    }

    /* Two segments: ptr0.buf1/len1 placement, max token, max length. */
    {
        uint8_t txp[32];
        struct Mwx7925TxpSeg segs[2] = {
            { 0xdeadbeefull, 4095u },
            { 0x12345678ull, 1u },
        };
        assert(mwx7925TxpBuild(0x7fffu, segs, 2, txp));
        assert(rdLe16(txp + 0) == 0xffffu);        /* 0x7fff | VALID */
        assert(rdLe16(txp + 2) == 0u && rdLe16(txp + 4) == 0u &&
               rdLe16(txp + 6) == 0u);
        assert(rdLe32(txp + 8) == 0xdeadbeefu);
        assert(rdLe16(txp + 12) == 0x0fffu);       /* not last */
        assert(rdLe16(txp + 14) == 0x8001u);       /* last | len 1 */
        assert(rdLe32(txp + 16) == 0x12345678u);
        assert(rdLe32(txp + 20) == 0u && rdLe16(txp + 24) == 0u &&
               rdLe16(txp + 26) == 0u && rdLe32(txp + 28) == 0u);

        struct Mwx7925TxpInfo ti;
        assert(mwx7925TxpParse(txp, &ti));
        assert(ti.valid && ti.tokenId == 0x7fffu && ti.nseg == 2u);
        assert(ti.addr[0] == 0xdeadbeefu && ti.len[0] == 4095u &&
               !ti.last[0]);
        assert(ti.addr[1] == 0x12345678u && ti.len[1] == 1u &&
               ti.last[1]);
    }

    /* Three segments: LAST lands on ptr1.len0 (buf0). */
    {
        uint8_t txp[32];
        struct Mwx7925TxpSeg segs[3] = {
            { 0x000000a0ull, 10u },
            { 0x000000b0ull, 20u },
            { 0x000000c0ull, 30u },
        };
        assert(mwx7925TxpBuild(0x0001u, segs, 3, txp));
        static const uint8_t exp[32] = {
            0x01, 0x80, 0, 0, 0, 0, 0, 0,
            0xa0, 0x00, 0x00, 0x00,  /* ptr0.buf0 */
            0x0a, 0x00,              /* ptr0.len0=10 */
            0x14, 0x00,              /* ptr0.len1=20 */
            0xb0, 0x00, 0x00, 0x00,  /* ptr0.buf1 */
            0xc0, 0x00, 0x00, 0x00,  /* ptr1.buf0 */
            0x1e, 0x80,              /* ptr1.len0=30|LAST */
            0x00, 0x00,              /* ptr1.len1 */
            0x00, 0x00, 0x00, 0x00,  /* ptr1.buf1 */
        };
        assert(memcmp(txp, exp, sizeof(exp)) == 0);

        struct Mwx7925TxpInfo ti;
        assert(mwx7925TxpParse(txp, &ti));
        assert(ti.nseg == 3u);
        assert(ti.addr[0] == 0xa0u && ti.len[0] == 10u && !ti.last[0]);
        assert(ti.addr[1] == 0xb0u && ti.len[1] == 20u && !ti.last[1]);
        assert(ti.addr[2] == 0xc0u && ti.len[2] == 30u && ti.last[2]);
    }

    /* Four segments: full literal check, LAST on ptr1.len1 (buf1). */
    {
        uint8_t txp[32];
        struct Mwx7925TxpSeg segs[4] = {
            { 0x11111111ull, 100u },
            { 0x22222222ull, 200u },
            { 0x33333333ull, 300u },
            { 0x44444444ull, 400u },
        };
        assert(mwx7925TxpBuild(0x2au, segs, 4, txp));
        static const uint8_t exp[32] = {
            0x2a, 0x80, 0, 0, 0, 0, 0, 0,
            0x11, 0x11, 0x11, 0x11,
            0x64, 0x00,
            0xc8, 0x00,
            0x22, 0x22, 0x22, 0x22,
            0x33, 0x33, 0x33, 0x33,
            0x2c, 0x01,
            0x90, 0x81,              /* 400 | 0x8000 = 0x8190 */
            0x44, 0x44, 0x44, 0x44,
        };
        assert(memcmp(txp, exp, sizeof(exp)) == 0);

        struct Mwx7925TxpInfo ti;
        assert(mwx7925TxpParse(txp, &ti));
        assert(ti.valid && ti.tokenId == 0x2au && ti.nseg == 4u);
        for (uint32_t i = 0; i < 4; i++) {
            assert(ti.addr[i] == segs[i].addr);
            assert(ti.len[i] == segs[i].len);
            assert(ti.last[i] == (i == 3u));
        }
    }

    /* Builder validation failures. */
    {
        uint8_t txp[32];
        struct Mwx7925TxpSeg ok = { 0x1000ull, 64u };
        assert(!mwx7925TxpBuild(0, 0, 1, txp));
        assert(!mwx7925TxpBuild(0, &ok, 1, 0));
        assert(!mwx7925TxpBuild(0, &ok, 0, txp));
        assert(!mwx7925TxpBuild(0, &ok, 5, txp));
        assert(!mwx7925TxpBuild(0x8000u, &ok, 1, txp));
        struct Mwx7925TxpSeg bad = { 0x100000000ull, 64u };
        assert(!mwx7925TxpBuild(0, &bad, 1, txp));
        bad.addr = 0x1000ull;
        bad.len = 0;
        assert(!mwx7925TxpBuild(0, &bad, 1, txp));
        bad.len = 4096u;
        assert(!mwx7925TxpBuild(0, &bad, 1, txp));
        bad.len = 0xffffffffu;
        assert(!mwx7925TxpBuild(0, &bad, 1, txp));
        bad.len = 4095u;
        bad.addr = 0xffffffffull;
        assert(mwx7925TxpBuild(0xffffu & 0x7fffu, &bad, 1, txp));
    }

    /* Parser validation failures and trailing-slot handling. */
    {
        uint8_t txp[32];
        struct Mwx7925TxpSeg seg = { 0x1000ull, 64u };
        struct Mwx7925TxpInfo ti;
        assert(!mwx7925TxpParse(0, &ti));
        assert(!mwx7925TxpParse(txp, 0));

        memset(txp, 0, sizeof(txp));
        assert(!mwx7925TxpParse(txp, &ti));       /* no valid / no last */

        assert(mwx7925TxpBuild(0x12u, &seg, 1, txp));
        txp[1] &= 0x7fu;                           /* clear VALID (bit15) */
        assert(!mwx7925TxpParse(txp, &ti));

        assert(mwx7925TxpBuild(0x12u, &seg, 1, txp));
        txp[12] = 0;
        txp[13] = 0;                               /* zero len */
        assert(!mwx7925TxpParse(txp, &ti));

        assert(mwx7925TxpBuild(0x12u, &seg, 1, txp));
        txp[13] &= 0x7fu;                          /* clear LAST */
        assert(!mwx7925TxpParse(txp, &ti));

        /* All four slots nonzero but none marked LAST -> reject. */
        assert(mwx7925TxpBuild(0x12u, &seg, 1, txp));
        txp[13] &= 0x7fu;
        txp[15] = 0x01;
        txp[25] = 0x01;
        txp[27] = 0x01;
        assert(!mwx7925TxpParse(txp, &ti));

        /* Garbage after LAST is ignored by the parser. */
        assert(mwx7925TxpBuild(0x12u, &seg, 1, txp));
        memset(txp + 14, 0xff, 18);
        assert(mwx7925TxpParse(txp, &ti));
        assert(ti.nseg == 1u && ti.len[0] == 64u && ti.last[0]);
    }

    /* Pack TXWI (32B) + TXP (32B) into 64 bytes, with failure atomicity. */
    {
        uint8_t frame[64];
        memset(frame, 0, sizeof(frame));
        struct Mwx7925TxwiParams p;
        memset(&p, 0, sizeof(p));
        p.frame.data = frame;
        p.frame.len = 100;
        p.frame.fc = 0x0088;
        p.frame.hdrLen = 26;
        p.frame.tid = 5;
        p.wlanIdx = 0x123;
        p.omacIdx = 2;
        p.bandIdx = 1;
        p.wmmIdx = 1;
        p.ac = 1;
        p.vifPresent = true;
        p.isMmio = true;
        struct Mwx7925Txwi txwi;
        assert(mwx7925TxwiBuild(&p, &txwi));
        assert(txwi.d[0] == 0x0c000084u);

        struct Mwx7925TxpSeg segs[2] = {
            { 0x22220000ull, 1500u },
            { 0x33330000ull, 300u },
        };
        uint8_t out[64];
        memset(out, 0xaa, sizeof(out));
        assert(mwx7925TxwiTxpPack(&txwi, 0x4567u, segs, 2, out));

        uint8_t txwiBytes[32], txpBytes[32];
        mwx7925TxwiToBytes(&txwi, txwiBytes);
        assert(mwx7925TxpBuild(0x4567u, segs, 2, txpBytes));
        assert(memcmp(out, txwiBytes, 32) == 0);
        assert(memcmp(out + 32, txpBytes, 32) == 0);
        assert(rdLe16(out + 32) == 0xc567u);       /* 0x4567 | VALID */
        assert(rdLe32(out + 40) == 0x22220000u);   /* TXP ptr0.buf0 */
        assert(rdLe32(out + 48) == 0x33330000u);   /* TXP ptr0.buf1 */

        struct Mwx7925TxpInfo ti;
        assert(mwx7925TxpParse(out + 32, &ti));
        assert(ti.tokenId == 0x4567u && ti.nseg == 2u);
        assert(ti.addr[0] == 0x22220000u && ti.len[0] == 1500u &&
               !ti.last[0]);
        assert(ti.addr[1] == 0x33330000u && ti.len[1] == 300u &&
               ti.last[1]);

        /* Invalid pack must leave the destination untouched. */
        memset(out, 0xaa, sizeof(out));
        struct Mwx7925TxpSeg bad = { 0x1000ull, 0u };
        assert(!mwx7925TxwiTxpPack(&txwi, 1u, &bad, 1, out));
        for (uint32_t i = 0; i < sizeof(out); i++)
            assert(out[i] == 0xaa);
        assert(!mwx7925TxwiTxpPack(0, 1u, segs, 1, out));
        assert(!mwx7925TxwiTxpPack(&txwi, 1u, segs, 1, 0));
    }

    printf("MWX_7925_TXP_TEST_OK\n");
    return 0;
}
