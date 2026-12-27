/*
 * Mwx7925Txp.h — P10 Connac3 (MT7925) hardware TXP descriptor helpers.
 *
 * MT7925 is a PCIe/MMIO Connac3 device: is_mt76_fw_txp() returns false, so
 * Linux mt7925_pci_mac.c appends `struct mt76_connac_hw_txp` (32 bytes)
 * right after the 8-dword TXWI (Mwx7925Txwi.h).  The 64-byte TXWI+TXP buffer
 * is the only ring buffer the hardware needs: the TXP embeds up to
 * MT_HW_TXP_MAX_BUF_NUM (4) payload DMA buffer addresses/lengths and the
 * msdu token id.
 *
 * Layout (Linux mt76_connac.h / mt76_connac_mac.c
 * mt76_connac_write_hw_txp, OpenBSD if_mwxreg.h struct mt76_txwi):
 *   bytes  0.. 7  __le16 msdu_id[4]   (msdu_id[0] = token | BIT(15))
 *   bytes  8..19  ptr[0]: buf0 le32@8, len0 le16@12, len1 le16@14,
 *                         buf1 le32@16
 *   bytes 20..31  ptr[1]: buf0 le32@20, len0 le16@24, len1 le16@26,
 *                         buf1 le32@28
 * Each len word is (len & 0x0fff) | (last ? 0x8000 : 0).  The payload
 * buffers are packed in order seg0..seg3; the last segment carries
 * MT_TXD_LEN_LAST (BIT(15)).  Note: the MT_TXP_* GENMASK constants in
 * mt76_connac3_mac.h (TXP0_TOKEN_ID0, TXP1_TID_ADDBA, TXP3_ML0_MASK, ...)
 * are not used by this PCIe hw TXP path in the reference sources; the
 * hw_txp layout above follows mt76_connac_write_hw_txp().
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Txp_h
#define Mwx7925Txp_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Txwi.h"

#define MWX7925_TXP_SIZE_DW             8u
#define MWX7925_TXP_SIZE_BYTES          32u
#define MWX7925_TXWI_TXP_SIZE_DW        (MWX7925_TXWI_DWORDS + MWX7925_TXP_SIZE_DW)
#define MWX7925_TXWI_TXP_SIZE_BYTES     (MWX7925_TXWI_BYTES + MWX7925_TXP_SIZE_BYTES)
#define MWX7925_TXP_MAX_MSDU_NUM        4u  /* MT_HW_TXP_MAX_MSDU_NUM */
#define MWX7925_TXP_MAX_BUF_NUM         4u  /* MT_HW_TXP_MAX_BUF_NUM */
#define MWX7925_TXP_PTR_NUM             2u  /* MAX_BUF_NUM / 2 */
#define MWX7925_TXP_MSDU_ID_VALID       0x8000u /* MT_MSDU_ID_VALID */
#define MWX7925_TXP_MSDU_ID_MASK        0x7fffu
#define MWX7925_TXP_LEN_MASK            0x0fffu /* MT_TXD_LEN_MASK */
#define MWX7925_TXP_LEN_LAST            0x8000u /* MT_TXD_LEN_LAST (connac2/3) */

/* Byte offsets inside the 32-byte TXP. */
#define MWX7925_TXP_MSDU_ID_OFF         0u
#define MWX7925_TXP_PTR0_OFF            8u
#define MWX7925_TXP_PTR_SIZE            12u
#define MWX7925_TXP_PTR_BUF0_OFF        0u
#define MWX7925_TXP_PTR_LEN0_OFF        4u
#define MWX7925_TXP_PTR_LEN1_OFF        6u
#define MWX7925_TXP_PTR_BUF1_OFF        8u
#define MWX7925_TXP_PTR1_OFF            (MWX7925_TXP_PTR0_OFF + MWX7925_TXP_PTR_SIZE)

struct Mwx7925TxpSeg {
    uint64_t addr;      /* DMA address (low 32 bits stored, <= UINT32_MAX) */
    uint32_t len;       /* payload length in bytes (1..4095) */
};

struct Mwx7925TxpInfo {
    uint16_t tokenId;   /* msdu_id[0] & 0x7fff */
    uint8_t nseg;       /* number of populated segments (1..4) */
    bool valid;         /* MSDU_ID_VALID bit set */
    uint32_t addr[MWX7925_TXP_MAX_BUF_NUM];
    uint16_t len[MWX7925_TXP_MAX_BUF_NUM];
    bool last[MWX7925_TXP_MAX_BUF_NUM];
};

/*
 * Build a 32-byte hardware TXP from up to 4 payload segments.  Returns false
 * for null pointers, 0 or >4 segments, token id > 0x7fff, address above
 * 4 GiB, or a segment length outside 1..4095 (the descriptor masks these,
 * so reject rather than silently truncate).  out is zero-filled on entry.
 */
static inline bool
mwx7925TxpBuild(uint16_t tokenId, const struct Mwx7925TxpSeg *segs,
                uint8_t nseg, uint8_t out[MWX7925_TXP_SIZE_BYTES])
{
    uint8_t i;

    if (!out || !segs || nseg == 0u || nseg > MWX7925_TXP_MAX_BUF_NUM)
        return false;
    if (tokenId & ~MWX7925_TXP_MSDU_ID_MASK)
        return false;

    mwx7925McuZero(out, MWX7925_TXP_SIZE_BYTES);
    mwx7925PutLe16(out + MWX7925_TXP_MSDU_ID_OFF,
                   (uint16_t)(MWX7925_TXP_MSDU_ID_VALID |
                              (tokenId & MWX7925_TXP_MSDU_ID_MASK)));

    for (i = 0; i < nseg; i++) {
        uint32_t ptrBase, bufOff, lenOff;
        uint16_t lenWord;

        if (segs[i].addr > 0xffffffffull)
            return false;
        if (segs[i].len == 0u || segs[i].len > MWX7925_TXP_LEN_MASK)
            return false;

        ptrBase = MWX7925_TXP_PTR0_OFF +
                  (uint32_t)(i / 2u) * MWX7925_TXP_PTR_SIZE;
        if ((i & 1u) == 0u) {
            bufOff = ptrBase + MWX7925_TXP_PTR_BUF0_OFF;
            lenOff = ptrBase + MWX7925_TXP_PTR_LEN0_OFF;
        } else {
            bufOff = ptrBase + MWX7925_TXP_PTR_BUF1_OFF;
            lenOff = ptrBase + MWX7925_TXP_PTR_LEN1_OFF;
        }

        lenWord = (uint16_t)(segs[i].len & MWX7925_TXP_LEN_MASK);
        if (i == nseg - 1u)
            lenWord |= MWX7925_TXP_LEN_LAST;

        mwx7925PutLe32(out + bufOff, (uint32_t)segs[i].addr);
        mwx7925PutLe16(out + lenOff, lenWord);
    }
    return true;
}

/*
 * Parse a 32-byte hardware TXP back into up to 4 segments (logical order:
 * ptr0.buf0, ptr0.buf1, ptr1.buf0, ptr1.buf1), stopping at the LAST flag.
 * Returns false for null args, missing MSDU_ID_VALID, a zero length before
 * LAST, or no LAST flag inside the four slots.
 */
static inline bool
mwx7925TxpParse(const uint8_t *buf, struct Mwx7925TxpInfo *out)
{
    static const uint8_t bufOffs[MWX7925_TXP_MAX_BUF_NUM] = {
        MWX7925_TXP_PTR0_OFF + MWX7925_TXP_PTR_BUF0_OFF,
        MWX7925_TXP_PTR0_OFF + MWX7925_TXP_PTR_BUF1_OFF,
        MWX7925_TXP_PTR1_OFF + MWX7925_TXP_PTR_BUF0_OFF,
        MWX7925_TXP_PTR1_OFF + MWX7925_TXP_PTR_BUF1_OFF,
    };
    static const uint8_t lenOffs[MWX7925_TXP_MAX_BUF_NUM] = {
        MWX7925_TXP_PTR0_OFF + MWX7925_TXP_PTR_LEN0_OFF,
        MWX7925_TXP_PTR0_OFF + MWX7925_TXP_PTR_LEN1_OFF,
        MWX7925_TXP_PTR1_OFF + MWX7925_TXP_PTR_LEN0_OFF,
        MWX7925_TXP_PTR1_OFF + MWX7925_TXP_PTR_LEN1_OFF,
    };
    uint16_t id;
    uint8_t i, n = 0;
    bool foundLast = false;

    if (!buf || !out)
        return false;
    mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));

    id = mwx7925GetLe16(buf + MWX7925_TXP_MSDU_ID_OFF);
    out->valid = (id & MWX7925_TXP_MSDU_ID_VALID) != 0u;
    out->tokenId = (uint16_t)(id & MWX7925_TXP_MSDU_ID_MASK);
    if (!out->valid)
        return false;

    for (i = 0; i < MWX7925_TXP_MAX_BUF_NUM; i++) {
        uint16_t raw = mwx7925GetLe16(buf + lenOffs[i]);
        uint16_t len = (uint16_t)(raw & MWX7925_TXP_LEN_MASK);
        if (len == 0u)
            return false;
        out->addr[i] = mwx7925GetLe32(buf + bufOffs[i]);
        out->len[i] = len;
        out->last[i] = (raw & MWX7925_TXP_LEN_LAST) != 0u;
        n++;
        if (out->last[i]) {
            foundLast = true;
            break;
        }
    }
    out->nseg = n;
    return foundLast;
}

/*
 * Pack a complete 64-byte TXWI+TXP buffer: TXWI (32B, LE) followed by the
 * hardware TXP (32B, LE).  On builder failure out is left untouched.
 */
static inline bool
mwx7925TxwiTxpPack(const struct Mwx7925Txwi *txwi, uint16_t tokenId,
                   const struct Mwx7925TxpSeg *segs, uint8_t nseg,
                   uint8_t out[MWX7925_TXWI_TXP_SIZE_BYTES])
{
    uint8_t txp[MWX7925_TXP_SIZE_BYTES];
    uint32_t i;

    if (!txwi || !out)
        return false;
    if (!mwx7925TxpBuild(tokenId, segs, nseg, txp))
        return false;
    mwx7925TxwiToBytes(txwi, out);
    for (i = 0; i < MWX7925_TXP_SIZE_BYTES; i++)
        out[MWX7925_TXWI_BYTES + i] = txp[i];
    return true;
}

#endif /* Mwx7925Txp_h */
