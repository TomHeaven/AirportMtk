/*
 * Mwx7925Chan.h — P10 Connac3 (MT7925) channel context / domain helpers.
 *
 * Cross-checked against Linux mt7925_mcu.c (mt7925_mcu_set_chctx ->
 * __mt7925_mcu_alloc_bss_req + mt7925_mcu_bss_rlm_tlv;
 * mt7925_mcu_set_channel_domain) and OpenBSD mt7925_mcu_set_chctx /
 * mt7925_mcu_set_channel_domain.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Chan_h
#define Mwx7925Chan_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Rec.h"

#define MWX7925_CHAN_DOMAIN_HDR_SIZE    8u
#define MWX7925_CHAN_DOMAIN_NCH_SIZE    8u
#define MWX7925_CHAN_ENTRY_SIZE         8u
#define MWX7925_CHAN_DOMAIN_NCH_TAG     2u
#define MWX7925_CHAN_DOMAIN_CMD         MWX7925_MCU_UNI_CMD_SET_DOMAIN_INFO

/* BSS_INFO_UPDATE with only the RLM TLV (mt7925_mcu_set_chctx). */
#define MWX7925_BSS_CHCTX_REQ_SIZE      (MWX7925_BSS_REQ_HDR_SIZE + \
                                         MWX7925_BSS_RLM_TLV_SIZE)

/* ---- packed wire structures ------------------------------------------- */
struct Mwx7925ChanDomainHdr {
    uint8_t alpha2[4];
    uint8_t bw2g;   /* 0: 20/40, 1: 20, 2: 20/40/80, 3: 20/40/80/160, 4: ..8080 */
    uint8_t bw5g;
    uint8_t bw6g;
    uint8_t pad;
} MWX7925_PACKED;

struct Mwx7925ChanDomainNch {
    uint16_t tag;   /* 2 */
    uint16_t len;   /* sizeof(nch) + n_channels * 8 */
    uint8_t n2ch;
    uint8_t n5ch;
    uint8_t n6ch;
    uint8_t pad;
} MWX7925_PACKED;

struct Mwx7925ChanEntry {
    uint16_t hwValue;
    uint16_t pad;
    uint32_t flags;
} MWX7925_PACKED;

struct Mwx7925ChanDomainChan {
    uint16_t hwValue;
    uint32_t flags;
};

struct Mwx7925ChanDomainArgs {
    uint8_t alpha2[4];
    uint8_t bw2g;
    uint8_t bw5g;
    uint8_t bw6g;
    uint16_t count2g;
    uint16_t count5g;
    uint16_t count6g;
    const struct Mwx7925ChanDomainChan *ch2g;
    const struct Mwx7925ChanDomainChan *ch5g;
    const struct Mwx7925ChanDomainChan *ch6g;
};

/* Returns total payload size, or -1 if args are invalid. */
static inline int32_t
mwx7925ChanDomainSize(const struct Mwx7925ChanDomainArgs *a)
{
    uint32_t n;
    if (a == 0)
        return -1;
    if (a->count2g > 255u || a->count5g > 255u || a->count6g > 255u)
        return -1;
    if ((a->count2g != 0 && a->ch2g == 0) ||
        (a->count5g != 0 && a->ch5g == 0) ||
        (a->count6g != 0 && a->ch6g == 0))
        return -1;
    n = (uint32_t)a->count2g + a->count5g + a->count6g;
    return (int32_t)(MWX7925_CHAN_DOMAIN_HDR_SIZE +
                     MWX7925_CHAN_DOMAIN_NCH_SIZE +
                     n * MWX7925_CHAN_ENTRY_SIZE);
}

/*
 * Build the SET_DOMAIN_INFO payload (no UNI TXD):
 * hdr(8) + n_ch TLV(8) + channel entries (2G then 5G then 6G, 8B each).
 * n_ch.len = 8 + n_channels * 8.  Returns payload bytes or -1.
 */
static inline int32_t
mwx7925ChanDomainBuild(uint8_t *dst, uint32_t cap,
                       const struct Mwx7925ChanDomainArgs *a)
{
    int32_t sz = mwx7925ChanDomainSize(a);
    uint32_t off;
    uint32_t total;
    uint32_t i;

    if (dst == 0 || sz < 0 || (uint32_t)sz > cap)
        return -1;
    mwx7925McuZero(dst, (uint32_t)sz);
    total = (uint32_t)a->count2g + a->count5g + a->count6g;

    /* header (alpha2 + bandwidth caps + pad) */
    mwx7925McuCopy(dst, a->alpha2, 4);
    dst[4] = a->bw2g;
    dst[5] = a->bw5g;
    dst[6] = a->bw6g;
    dst[7] = 0;

    /* n_ch TLV */
    mwx7925PutLe16(dst + 8, MWX7925_CHAN_DOMAIN_NCH_TAG);
    mwx7925PutLe16(dst + 10,
                   (uint16_t)(MWX7925_CHAN_DOMAIN_NCH_SIZE +
                              total * MWX7925_CHAN_ENTRY_SIZE));
    dst[12] = (uint8_t)a->count2g;
    dst[13] = (uint8_t)a->count5g;
    dst[14] = (uint8_t)a->count6g;
    dst[15] = 0;

    off = MWX7925_CHAN_DOMAIN_HDR_SIZE + MWX7925_CHAN_DOMAIN_NCH_SIZE;
    for (i = 0; i < a->count2g; i++) {
        mwx7925PutLe16(dst + off, a->ch2g[i].hwValue);
        mwx7925PutLe32(dst + off + 4, a->ch2g[i].flags);
        off += MWX7925_CHAN_ENTRY_SIZE;
    }
    for (i = 0; i < a->count5g; i++) {
        mwx7925PutLe16(dst + off, a->ch5g[i].hwValue);
        mwx7925PutLe32(dst + off + 4, a->ch5g[i].flags);
        off += MWX7925_CHAN_ENTRY_SIZE;
    }
    for (i = 0; i < a->count6g; i++) {
        mwx7925PutLe16(dst + off, a->ch6g[i].hwValue);
        mwx7925PutLe32(dst + off + 4, a->ch6g[i].flags);
        off += MWX7925_CHAN_ENTRY_SIZE;
    }
    return (int32_t)off;
}

/* ---- BSS_INFO_UPDATE RLM-only channel context ------------------------- */
struct Mwx7925BssChctxArgs {
    uint8_t bssIdx;
    uint8_t controlChannel;
    uint8_t centerChan;
    uint8_t centerChan2;
    uint8_t bw;
    uint8_t txStreams;
    uint8_t rxStreams;
    uint8_t htOpInfo;
    uint8_t band;       /* 1: 2.4G, 2: 5G, 3: 6G */
};

/* Build bss_req_hdr(4) + RLM TLV(16) = 20 bytes (Linux set_chctx). */
static inline int32_t
mwx7925BssBuildChctx(uint8_t *dst, uint32_t cap,
                     const struct Mwx7925BssChctxArgs *a)
{
    if (dst == 0 || a == 0 || cap < MWX7925_BSS_CHCTX_REQ_SIZE)
        return -1;
    mwx7925McuZero(dst, MWX7925_BSS_CHCTX_REQ_SIZE);
    dst[0] = a->bssIdx;
    mwx7925TlvWriteHdr(dst + 4, MWX7925_UNI_BSS_INFO_RLM,
                       (uint16_t)MWX7925_BSS_RLM_TLV_SIZE);
    dst[8] = a->controlChannel;
    dst[9] = a->centerChan;
    dst[10] = a->centerChan2;
    dst[11] = a->bw;
    dst[12] = a->txStreams;
    dst[13] = a->rxStreams;
    dst[14] = a->htOpInfo;
    dst[15] = mwx7925BssRlmSco(a->controlChannel, a->centerChan);
    dst[16] = a->band;
    return (int32_t)MWX7925_BSS_CHCTX_REQ_SIZE;
}

#endif /* Mwx7925Chan_h */
