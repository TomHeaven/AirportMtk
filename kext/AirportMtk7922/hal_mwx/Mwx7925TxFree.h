/*
 * Mwx7925TxFree.h — P10 Connac3 (MT7925) TXFREE (TX completion) helpers.
 *
 * Ported from OpenBSD sys/dev/pci/if_mwxreg.h (MT7925_TX_FREE_INFO_*) and
 * mt7925_mac_tx_free() in if_mwx.c; cross-checked against Linux
 * mt7925_mac.c (mt7925_mac_tx_free): a PAIR word carries WLAN_ID, a HEADER
 * word carries COUNT (retries = count ? count-1 : 0) and STAT (non-zero =
 * failed), while plain data words carry two 15-bit MSDU IDs (0x7fff =
 * invalid).  Header-only and kernel-independent.
 */
#ifndef Mwx7925TxFree_h
#define Mwx7925TxFree_h

#include <stdint.h>
#include <stdbool.h>

#define MWX7925_TXF_PAIR                (1u << 31)
#define MWX7925_TXF_HEADER              (1u << 30)
#define MWX7925_TXF_STAT_MASK           0x30000000u   /* GENMASK(29,28) */
#define MWX7925_TXF_STAT_SHIFT          28
#define MWX7925_TXF_COUNT_MASK          0x0f000000u   /* GENMASK(27,24) */
#define MWX7925_TXF_COUNT_SHIFT         24
#define MWX7925_TXF_WLAN_ID_MASK        0x00fff000u   /* GENMASK(23,12) */
#define MWX7925_TXF_WLAN_ID_SHIFT       12
#define MWX7925_TXF_MSDU_ID_MASK        0x00007fffu   /* bits 0..14 / 15..29 */
#define MWX7925_TXF_MSDU_ID_INVALID     0x00007fffu
#define MWX7925_TXF_MSDU1_SHIFT         15

struct Mwx7925TxFreeInfo {
    uint8_t pair;
    uint8_t header;
    uint8_t stat;
    uint8_t count;
    uint16_t wlanId;
    uint16_t msduId0;
    uint16_t msduId1;
};

static inline void
mwx7925ParseTxFree(uint32_t txval, struct Mwx7925TxFreeInfo *out)
{
    if (out == 0)
        return;
    out->pair = (txval & MWX7925_TXF_PAIR) != 0;
    out->header = (txval & MWX7925_TXF_HEADER) != 0;
    out->stat = (uint8_t)((txval & MWX7925_TXF_STAT_MASK) >>
                          MWX7925_TXF_STAT_SHIFT);
    out->count = (uint8_t)((txval & MWX7925_TXF_COUNT_MASK) >>
                           MWX7925_TXF_COUNT_SHIFT);
    out->wlanId = (uint16_t)((txval & MWX7925_TXF_WLAN_ID_MASK) >>
                             MWX7925_TXF_WLAN_ID_SHIFT);
    out->msduId0 = (uint16_t)(txval & MWX7925_TXF_MSDU_ID_MASK);
    out->msduId1 = (uint16_t)((txval >> MWX7925_TXF_MSDU1_SHIFT) &
                              MWX7925_TXF_MSDU_ID_MASK);
}

#endif /* Mwx7925TxFree_h */
