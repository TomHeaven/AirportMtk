/*
 * Mwx7925Pwr.h — P10 Connac3 (MT7925) TX power helper (CLC/SKU/SAR).
 *
 * Ported from mt7925-macos itl_power.h / itlmt7925_pwr.cpp
 * (parseSar/buildSku/sarFor/clcRuleBounds/clcSegmentBounds/clcSend/
 * m3TxPower) and Linux mt7925_mcu_set_clc / mt7925_mcu_rate_txpower
 * (UNI SET_POWER_LIMIT = 0x2c: tag 3 = CLC segment, tag 1 = SKU batch).
 *
 * Header-only, kernel-independent; no driver wiring yet (P10-4i).
 */
#ifndef Mwx7925Pwr_h
#define Mwx7925Pwr_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

/* UNI command IDs / tags (Linux mt7925_mcu.h, itlmt7925_pwr.cpp) */
#define MWX7925_PWR_UNI_SET_POWER_LIMIT 0x2cu
#define MWX7925_PWR_UNI_EFUSE_CTRL      0x2du
#define MWX7925_PWR_FW_TYPE_CLC         2u
#define MWX7925_PWR_CLC_TAG             3u
#define MWX7925_PWR_SKU_TAG             1u
#define MWX7925_PWR_ENV_INDOOR          1u

/* CLC layout */
#define MWX7925_PWR_CLC_HDR_SIZE        16u
#define MWX7925_PWR_CLC_RULE_SIZE       8u
#define MWX7925_PWR_CLC_SEG_DESC_SIZE   16u
#define MWX7925_PWR_CLC_MAX_SEGMENT     2048u
#define MWX7925_PWR_CLC_REQ_HDR_BYTES   84u

/* SKU layout: 449 entries, 127 = no limit, batches of up to 3 channels */
#define MWX7925_PWR_SKU_LEN             449u
#define MWX7925_PWR_SKU_NO_LIMIT        127
#define MWX7925_PWR_SKU_BATCH_MAX       3u
#define MWX7925_PWR_SKU_HEADER_BYTES    52u
#define MWX7925_PWR_SKU_ENTRY_BYTES     (1u + MWX7925_PWR_SKU_LEN)

/* ACPI SAR frequency ranges (MHz), matching mt792x_asar_range_pwr() */
#define MWX7925_PWR_SAR_RANGES          11u

struct Mwx7925PwrSarRange {
    uint16_t start;
    uint16_t end;
};

static const struct Mwx7925PwrSarRange mwx7925PwrSarTable[MWX7925_PWR_SAR_RANGES] = {
    { 2402, 2494 }, { 5150, 5350 }, { 5350, 5470 }, { 5470, 5725 },
    { 5725, 5950 }, { 5945, 6165 }, { 6165, 6405 }, { 6405, 6525 },
    { 6525, 6705 }, { 6705, 6865 }, { 6865, 7125 },
};

/* Channel flags in UNI SET_DOMAIN_INFO (Linux nl80211/ieee80211 flags). */
#define MWX7925_PWR_CHAN_F_NO_IR        0x02u
#define MWX7925_PWR_CHAN_F_RADAR        0x08u

static inline int
mwx7925PwrUpcase(int c)
{
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 'A';
    return c;
}

/*
 * Normalize a country/WCL alpha-2: upper-case two ASCII letters; "00", "XZ"
 * and "ZZ" (unknown/world) map to "00" (WTLWireless opSetCountry).  Returns
 * false for malformed input.
 */
static inline bool
mwx7925PwrNormalizeCountry(const char *in, uint8_t out[2])
{
    int a, b;
    if (in == 0 || out == 0 || in[0] == '\0' || in[1] == '\0')
        return false;
    if (in[0] == '0' && in[1] == '0') {
        out[0] = '0';
        out[1] = '0';
        return true;
    }
    a = mwx7925PwrUpcase((unsigned char)in[0]);
    b = mwx7925PwrUpcase((unsigned char)in[1]);
    if (a < 'A' || a > 'Z' || b < 'A' || b > 'Z')
        return false;
    if ((a == 'X' && b == 'Z') || (a == 'Z' && b == 'Z')) {
        out[0] = '0';
        out[1] = '0';
        return true;
    }
    out[0] = (uint8_t)a;
    out[1] = (uint8_t)b;
    return true;
}

/* FCC countries keep the US channel set (WTLWireless fccCountry). */
static inline bool
mwx7925PwrFccCountry(const uint8_t cc[2])
{
    if (cc == 0)
        return false;
    switch (cc[0]) {
    case 'U': return cc[1] == 'S';          /* US */
    case 'C': return cc[1] == 'A';          /* CA */
    case 'P': return cc[1] == 'R' || cc[1] == 'M'; /* PR, MP */
    case 'G': return cc[1] == 'U';          /* GU */
    case 'V': return cc[1] == 'I';          /* VI */
    case 'A': return cc[1] == 'S';          /* AS */
    case 'M': return cc[1] == 'P';          /* MP */
    default: return false;
    }
}

/*
 * Regulatory channel set for a country (WTLWireless domainChannels): FCC
 * keeps 1-11 + 36-165 with DFS passive; elsewhere add 12-13 passive and make
 * 149-165 passive too (never louder than the US set).  Returns total count;
 * ch2[13]/fl2[13] and ch5[25]/fl5[25] are optional.
 */
static inline uint32_t
mwx7925PwrDomainChannels(const uint8_t cc[2], uint8_t ch2[13], uint8_t fl2[13],
                         uint8_t ch5[25], uint8_t fl5[25],
                         uint8_t *n2, uint8_t *n5)
{
    static const uint8_t k2[11] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
    };
    static const uint8_t k2x[2] = { 12, 13 };
    static const uint8_t k5[25] = {
        36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116,
        120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165
    };
    bool fcc = mwx7925PwrFccCountry(cc);
    uint32_t a = 0, b = 0, i;
    uint8_t chunk;

    for (i = 0; i < 11u; i++) {
        if (ch2 != 0) ch2[a] = k2[i];
        if (fl2 != 0) fl2[a] = 0;
        a++;
    }
    if (!fcc) {
        for (i = 0; i < 2u; i++) {
            if (ch2 != 0) ch2[a] = k2x[i];
            if (fl2 != 0) fl2[a] = (uint8_t)MWX7925_PWR_CHAN_F_NO_IR;
            a++;
        }
    }
    if (n2 != 0)
        *n2 = (uint8_t)a;
    for (i = 0; i < 25u; i++) {
        chunk = k5[i];
        if (ch5 != 0) ch5[b] = chunk;
        if (fl5 != 0) {
            if (chunk >= 52u && chunk <= 144u)
                fl5[b] = (uint8_t)(MWX7925_PWR_CHAN_F_NO_IR |
                                   MWX7925_PWR_CHAN_F_RADAR);
            else if (!fcc && chunk >= 149u)
                fl5[b] = (uint8_t)MWX7925_PWR_CHAN_F_NO_IR;
            else
                fl5[b] = 0;
        }
        b++;
    }
    if (n5 != 0)
        *n5 = (uint8_t)b;
    return a + b;
}

/* Is ch a primary channel of the selected country domain?  Sets *bandOut
 * (1 = 2.4 GHz, 2 = 5 GHz) when allowed. */
static inline bool
mwx7925PwrChannelAllowed(const uint8_t cc[2], uint8_t ch, uint8_t *bandOut)
{
    uint8_t c2[13], f2[13], c5[25], f5[25];
    uint8_t n2 = 0, n5 = 0, i;
    if (bandOut != 0)
        *bandOut = 0;
    mwx7925PwrDomainChannels(cc, c2, f2, c5, f5, &n2, &n5);
    for (i = 0; i < n2; i++) {
        if (c2[i] == ch) {
            if (bandOut != 0)
                *bandOut = 1;
            return true;
        }
    }
    for (i = 0; i < n5; i++) {
        if (c5[i] == ch) {
            if (bandOut != 0)
                *bandOut = 2;
            return true;
        }
    }
    return false;
}

/* Fill a 449-entry SKU table with limit v (unused entries stay 127). */
static inline void
mwx7925PwrBuildSku(int8_t *sku, int8_t v, bool band2g)
{
    uint32_t o;
    uint32_t i;

    if (sku == 0)
        return;
    for (i = 0; i < MWX7925_PWR_SKU_LEN; i++)
        sku[i] = (int8_t)MWX7925_PWR_SKU_NO_LIMIT;
    if (band2g) {
        for (i = 0; i < 4u; i++)           /* CCK */
            sku[i] = v;
    }
    o = 4u;
    for (i = 0; i < 8u; i++)               /* OFDM: 8 entries, then skip */
        sku[o + i] = v;                    /* 4*8=32 B (Linux offset += 8*5) */
    o += 8u * 5u;
    for (i = 0; i < 16u; i++)              /* HT 2 groups of 8 */
        sku[o + i] = v;
    o += 16u;
    sku[o++] = v;                          /* HT40 MCS32 */
    for (i = 0; i < 4u; i++) {             /* VHT 20/40/80/160: 10 of 12 */
        uint32_t j;
        for (j = 0; j < 10u; j++)
            sku[o + j] = v;
        o += 12u;
    }
    for (i = 0; i < 7u * 12u; i++)         /* HE RU */
        sku[o + i] = v;
    o += 7u * 12u;
    for (i = 0; i < 16u * 16u && o + i < MWX7925_PWR_SKU_LEN; i++)
        sku[o + i] = v;                    /* EHT */
}

/*
 * mt792x_asar_fits(): which layout an ACPI SAR table really has (some
 * BIOSes label a v2 table v1): len >= pre, (len-pre)%unit == 0, element
 * count at byte nrOff, count in [min,max].
 */
static inline bool
mwx7925PwrAsarFits(const uint8_t *t, int len, int pre, int unit, int nrOff,
                   int min, int max)
{
    int cnt;
    if (t == 0 || len < pre || ((len - pre) % unit) != 0)
        return false;
    cnt = (len - pre) / unit;
    return cnt >= min && cnt <= max && t[nrOff] == cnt;
}

/*
 * First dynamic profile (MTDS) + world geo row (MTGS, row 2 = WW), matching
 * mt792x_asar_range_pwr() / mt7925-macos parseSar().  sar[] entries are
 * 0.5 dBm units (127 = no limit); dynVer/geoVer 0 means no table/disabled.
 */
static inline void
mwx7925PwrParseSar(const uint8_t *dyn, int dl, const uint8_t *geo, int gl,
                   int8_t sar[MWX7925_PWR_SAR_RANGES], int *dynVer,
                   int *geoVer)
{
    const uint8_t *frp = 0;
    const uint8_t *band = 0;
    int nfrp = 0, nband = 0, i;

    if (sar == 0)
        return;
    for (i = 0; i < (int)MWX7925_PWR_SAR_RANGES; i++)
        sar[i] = (int8_t)MWX7925_PWR_SKU_NO_LIMIT;
    if (dl > 0 && mwx7925PwrAsarFits(dyn, dl, 6, 6, 5, 1, 8)) {
        frp = dyn + 6 + 1;
        nfrp = 5;
    } else if (dl > 0 && mwx7925PwrAsarFits(dyn, dl, 7, 12, 6, 1, 8)) {
        frp = dyn + 7 + 1;
        nfrp = 11;
    }
    if (frp == 0 || dyn[4] == 0u) {
        if (dynVer != 0)
            *dynVer = 0;
        if (geoVer != 0)
            *geoVer = 0;
        return;
    }
    if (gl > 0 && mwx7925PwrAsarFits(geo, gl, 6, 5, 5, 3, 8)) {
        band = geo + 6 + 2 * 5 + 1;
        nband = 2;
    } else if (gl > 0 && mwx7925PwrAsarFits(geo, gl, 7, 7, 6, 3, 8)) {
        band = geo + 7 + 2 * 7 + 1;
        nband = 3;
    }
    for (i = 0; i < (int)MWX7925_PWR_SAR_RANGES && i < nfrp; i++) {
        int p = frp[i] == 0xffu ? MWX7925_PWR_SKU_NO_LIMIT : frp[i];
        int b = mwx7925PwrSarTable[i].start >= 5945 ? 2 :
                mwx7925PwrSarTable[i].start >= 5150 ? 1 : 0;
        if (band != 0 && b < nband && band[2 * b] != 0xffu) {
            int g = band[2 * b];
            int o = band[2 * b + 1];
            p = (p + o < MWX7925_PWR_SKU_NO_LIMIT) ?
                p + o : MWX7925_PWR_SKU_NO_LIMIT;
            if (g < p)
                p = g;
        }
        sar[i] = (int8_t)(p > MWX7925_PWR_SKU_NO_LIMIT ?
                          MWX7925_PWR_SKU_NO_LIMIT : p);
    }
    if (dynVer != 0)
        *dynVer = nfrp == 11 ? 2 : 1;
    if (geoVer != 0)
        *geoVer = nband == 3 ? 2 : nband == 2 ? 1 : 0;
}

static inline int8_t
mwx7925PwrSarFor(const int8_t sar[MWX7925_PWR_SAR_RANGES], uint32_t freq)
{
    uint32_t i;

    if (sar == 0)
        return (int8_t)MWX7925_PWR_SKU_NO_LIMIT;
    for (i = 0; i < MWX7925_PWR_SAR_RANGES; i++) {
        if (freq >= mwx7925PwrSarTable[i].start &&
            freq < mwx7925PwrSarTable[i].end)
            return sar[i];
    }
    return (int8_t)MWX7925_PWR_SKU_NO_LIMIT;
}

/*
 * CLC rule-table bounds: offsets are relative to the 16-byte CLC header's
 * data area.  clc[8] = number of 16-byte segment descriptors, rule table
 * starts at clc[8]*16; its end is little-endian u32 at clc+20.
 */
static inline bool
mwx7925PwrClcRuleBounds(const uint8_t *clc, uint32_t len,
                        uint32_t *begin, uint32_t *end)
{
    uint32_t b, e, dataLen;

    if (clc == 0 || len < MWX7925_PWR_CLC_HDR_SIZE || clc[8] == 0u)
        return false;
    b = (uint32_t)clc[8] * MWX7925_PWR_CLC_SEG_DESC_SIZE;
    dataLen = len - MWX7925_PWR_CLC_HDR_SIZE;
    if (b > dataLen || dataLen - b < MWX7925_PWR_CLC_RULE_SIZE)
        return false;
    e = mwx7925GetLe32(clc + 20);
    if (e < b || e > dataLen || ((e - b) % MWX7925_PWR_CLC_RULE_SIZE) != 0u)
        return false;
    if (begin != 0)
        *begin = b;
    if (end != 0)
        *end = e;
    return true;
}

/* Segment offsets/sizes are relative to the CLC data area (clc + 16). */
static inline bool
mwx7925PwrClcSegmentBounds(const uint8_t *clc, uint32_t len, uint8_t idx,
                           uint32_t *offset, uint32_t *size)
{
    uint32_t dataLen, so, sl;
    const uint8_t *seg;

    if (clc == 0 || len < MWX7925_PWR_CLC_HDR_SIZE || idx == 0u ||
        idx > clc[8])
        return false;
    dataLen = len - MWX7925_PWR_CLC_HDR_SIZE;
    if ((uint32_t)clc[8] * MWX7925_PWR_CLC_SEG_DESC_SIZE > dataLen)
        return false;
    seg = clc + MWX7925_PWR_CLC_HDR_SIZE +
          ((uint32_t)idx - 1u) * MWX7925_PWR_CLC_SEG_DESC_SIZE;
    so = mwx7925GetLe32(seg + 4);
    sl = mwx7925GetLe32(seg + 8);
    if (sl == 0u || sl > MWX7925_PWR_CLC_MAX_SEGMENT || so > dataLen ||
        sl > dataLen - so)
        return false;
    if (offset != 0)
        *offset = so;
    if (size != 0)
        *size = sl;
    return true;
}

/*
 * Find the CLC table record for table index idx (0=POWER, 1=POWER_EXT) and
 * hardware encap (header t0.type bits 1:0).  Walks the record chain at
 * clcBase (each record starts with le32 len, byte 4 = idx, byte 7 = t0.type,
 * byte 8 = nr_seg).  Mirrors Linux mt7925_load_clc().
 */
static inline bool
mwx7925PwrClcFindTable(const uint8_t *clcBase, uint32_t len, uint8_t wantIdx,
                       uint8_t hwEncap, const uint8_t **out, uint32_t *outLen)
{
    uint32_t off = 0;

    if (clcBase == 0 || len < MWX7925_PWR_CLC_HDR_SIZE)
        return false;
    while (off + MWX7925_PWR_CLC_HDR_SIZE <= len) {
        const uint8_t *c = clcBase + off;
        uint32_t l = mwx7925GetLe32(c);
        if (l < MWX7925_PWR_CLC_HDR_SIZE || l > len - off)
            break;
        if ((c[4] & 0xfu) == (wantIdx & 0xfu) &&
            (c[7] & 3u) == (hwEncap & 3u)) {
            if (out != 0)
                *out = c;
            if (outLen != 0)
                *outLen = l;
            return true;
        }
        off += l;
    }
    return false;
}

/*
 * Find the 8-byte CLC rule {alpha2[2], type[2], seg_idx, flag, rsv[2]} for
 * cc in the table's rule range.  Returns false if not present.
 */
static inline bool
mwx7925PwrClcFindRule(const uint8_t *clc, uint32_t clen, const uint8_t cc[2],
                      uint8_t ruleOut[8])
{
    uint32_t begin = 0, end = 0, off;
    const uint8_t *data;

    if (clc == 0 || cc == 0 ||
        !mwx7925PwrClcRuleBounds(clc, clen, &begin, &end))
        return false;
    data = clc + MWX7925_PWR_CLC_HDR_SIZE;
    for (off = begin; off + MWX7925_PWR_CLC_RULE_SIZE <= end;
         off += MWX7925_PWR_CLC_RULE_SIZE) {
        const uint8_t *r = data + off;
        if (r[0] == cc[0] && r[1] == cc[1]) {
            if (ruleOut != 0)
                mwx7925McuCopy(ruleOut, r, 8u);
            return true;
        }
    }
    return false;
}

/*
 * Build one UNI SET_POWER_LIMIT CLC segment request (84-byte header +
 * segment bytes; tag 3 at offset 4, len = total-4, ver at 8, size at 10,
 * idx at 12, env at 13, alpha2/type at 16..19, payload at 84).
 * Returns total bytes or -1.
 */
static inline int32_t
mwx7925PwrBuildClcReq(uint8_t *dst, uint32_t cap, const uint8_t *clc,
                      uint32_t clen, const uint8_t rule[8], uint8_t env,
                      uint8_t idx)
{
    uint32_t so = 0, sl = 0, total;

    if (dst == 0 || clc == 0 || rule == 0)
        return -1;
    if (!mwx7925PwrClcSegmentBounds(clc, clen, rule[4], &so, &sl))
        return -1;
    total = MWX7925_PWR_CLC_REQ_HDR_BYTES + sl;
    if (total > cap || total > 0xffffu - 4u)
        return -1;
    mwx7925McuZero(dst, MWX7925_PWR_CLC_REQ_HDR_BYTES);
    mwx7925PutLe16(dst + 4, MWX7925_PWR_CLC_TAG);
    mwx7925PutLe16(dst + 6, (uint16_t)(total - 4u));
    dst[8] = clc[5];            /* ver */
    mwx7925PutLe16(dst + 10, (uint16_t)sl);
    dst[12] = idx;
    dst[13] = env;
    dst[16] = rule[0];
    dst[17] = rule[1];
    dst[18] = rule[2];
    dst[19] = rule[3];
    mwx7925McuCopy(dst + MWX7925_PWR_CLC_REQ_HDR_BYTES,
                   clc + MWX7925_PWR_CLC_HDR_SIZE + so, sl);
    return (int32_t)total;
}

/*
 * Build one UNI SET_POWER_LIMIT SKU batch (52-byte header + up to 3 entries
 * of {channel, SKU[449]}; tag 1 at offset 4, n_chan at 12, band at 13
 * (1=2.4G, 2=5G), last_msg at 14, alpha2 at 16..17).  Returns total bytes
 * or -1.
 */
static inline int32_t
mwx7925PwrBuildSkuBatch(uint8_t *dst, uint32_t cap, uint8_t band, bool last,
                        const uint8_t cc[2], const uint8_t *chans,
                        const int8_t *limits, uint32_t n)
{
    uint32_t total, j;

    if (dst == 0 || cc == 0 || chans == 0 || limits == 0 || n == 0u ||
        n > MWX7925_PWR_SKU_BATCH_MAX)
        return -1;
    total = MWX7925_PWR_SKU_HEADER_BYTES + n * MWX7925_PWR_SKU_ENTRY_BYTES;
    if (total > cap || total > 0xffffu - 4u)
        return -1;
    mwx7925McuZero(dst, MWX7925_PWR_SKU_HEADER_BYTES);
    mwx7925PutLe16(dst + 4, MWX7925_PWR_SKU_TAG);
    mwx7925PutLe16(dst + 6, (uint16_t)(total - 4u));
    dst[12] = (uint8_t)n;
    dst[13] = band;
    dst[14] = last ? 1u : 0u;
    dst[16] = cc[0];
    dst[17] = cc[1];
    for (j = 0; j < n; j++) {
        uint8_t *e = dst + MWX7925_PWR_SKU_HEADER_BYTES +
                     j * MWX7925_PWR_SKU_ENTRY_BYTES;
        e[0] = chans[j];
        mwx7925PwrBuildSku((int8_t *)(void *)(e + 1), limits[j], band == 1u);
    }
    return (int32_t)total;
}

#endif /* Mwx7925Pwr_h */
