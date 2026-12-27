/*
 * MwxDmaLayout.h — P9a-5 Connac2 DMA / ring layout selection.
 *
 * MT7902 differs from MT7921/MT7920/MT7922 in Linux mt7921_pci_latest.c
 * (mt7921_dma_init), mt792x_dma.c (mt792x_dma_prefetch) and mt7921.h:
 *   - MCU-WM TX queue is ring index 15 instead of 17;
 *   - RX ring 0 is larger (512 entries) and shared for Rx Event + Tx Done;
 *   - there is no separate MCU-WA ring (0xd4540);
 *   - WM2 RX-done IRQ mask is cleared;
 *   - prefetch table differs (RX rings 0..3, TX rings 0..6/15/16).
 *
 * Header-only and kernel-independent so host tests can pin the layout
 * against the Linux reference values before MtkMwx wires it in.
 */
#ifndef MwxDmaLayout_h
#define MwxDmaLayout_h

#include "MwxHwType.h"

#define MWX_TX_RING_BASE_REG        0xd4300u
#define MWX_RX_EVENT_RING_BASE_REG  0xd4500u
#define MWX_RX_DATA_RING_BASE_REG   0xd4520u
#define MWX_RX_MCU_WA_RING_BASE_REG 0xd4540u
#define MWX_DMA_RING_STRIDE         0x10u

#define MWX_TXQ_BAND0               0u
#define MWX_TXQ_FWDL                16u
#define MWX_TXQ_MCU_WM_DEFAULT      17u
#define MWX_TXQ_MCU_WM_MT7902       15u
#define MWX_TXQ_MCU_WM_MT7925       15u   /* 0xd4300 + 15*0x10 = 0xd43f0 */
#define MWX_TXQ_FWDL_MT7925         16u   /* 0xd4400 */

#define MWX_RX_EVENT_COUNT_DEFAULT  16u
#define MWX_RX_EVENT_COUNT_MT7902   512u
/* Ring descriptor counts.  Connac2 defaults match the values wired in
 * MtkMwx.cpp (MWX_TX_RING_COUNT / MWX_RX_RING_COUNT / ...).  MT7925 uses
 * Linux mt7925_mt7925.h sizes (TX data 2048, TX MCU 256, TX FWDL 128,
 * RX data 1536, RX MCU/event ring 512); OpenBSD mwx uses smaller counts
 * (256/256/16/256/16) - Linux is authoritative for MT7925 firmware. */
#define MWX_TX_DATA_COUNT_DEFAULT   256u
#define MWX_TX_MCU_COUNT_DEFAULT    256u
#define MWX_TX_FWDL_COUNT_DEFAULT   16u
#define MWX_RX_DATA_COUNT_DEFAULT   1024u
#define MWX_RX_MCU_COUNT_DEFAULT    256u
#define MWX_TX_DATA_COUNT_MT7925    2048u
#define MWX_TX_MCU_COUNT_MT7925     256u
#define MWX_TX_FWDL_COUNT_MT7925    128u
#define MWX_RX_DATA_COUNT_MT7925    1536u
#define MWX_RX_EVENT_COUNT_MT7925   512u
#define MWX_PREFETCH_COUNT_MAX      16u
#define MWX_PREFETCH_DEPTH          0x4u
#define MWX_PREFETCH_DEPTH_TX16     0x10u

struct MwxPrefetchEntry {
    uint8_t isTx;       /* 0 = RX ring, 1 = TX ring */
    uint8_t depth;      /* PREFETCH depth: 0x4 default, 0x10 for MT7925 TX0..3 */
    uint8_t ring;       /* ring index */
    uint16_t base;      /* PREFETCH(base, depth) */
};

struct MwxDmaLayout {
    uint32_t txMcuRingBase;
    uint32_t rxEventRingBase;
    uint32_t rxDataRingBase;
    uint32_t rxWaRingBase;
    uint16_t txDataCount;
    uint16_t txMcuCount;
    uint16_t txFwdlCount;
    uint16_t rxDataCount;
    uint16_t rxMcuCount;    /* MCU-WA ring count, 0 when no WA ring */
    uint16_t rxEventCount;
    bool hasMcuWaRing;
    bool wm2IrqEnabled;
    bool rxEventSharedWithTxDone;
    uint8_t prefetchCount;
    struct MwxPrefetchEntry prefetch[MWX_PREFETCH_COUNT_MAX];
};

static inline void
mwxDmaAddPrefetchD(struct MwxDmaLayout *l, uint8_t isTx, uint8_t ring,
                   uint16_t base, uint8_t depth)
{
    if (l->prefetchCount < MWX_PREFETCH_COUNT_MAX) {
        l->prefetch[l->prefetchCount].isTx = isTx;
        l->prefetch[l->prefetchCount].depth = depth;
        l->prefetch[l->prefetchCount].ring = ring;
        l->prefetch[l->prefetchCount].base = base;
        l->prefetchCount++;
    }
}

static inline void
mwxDmaAddPrefetch(struct MwxDmaLayout *l, uint8_t isTx, uint8_t ring,
                  uint16_t base)
{
    mwxDmaAddPrefetchD(l, isTx, ring, base, MWX_PREFETCH_DEPTH);
}

static inline struct MwxDmaLayout
mwxDmaLayout(enum MwxHwType t)
{
    struct MwxDmaLayout l = {};

    l.rxEventRingBase = MWX_RX_EVENT_RING_BASE_REG;
    l.rxDataRingBase = MWX_RX_DATA_RING_BASE_REG;
    l.rxWaRingBase = MWX_RX_MCU_WA_RING_BASE_REG;
    l.txDataCount = MWX_TX_DATA_COUNT_DEFAULT;
    l.txMcuCount = MWX_TX_MCU_COUNT_DEFAULT;
    l.txFwdlCount = MWX_TX_FWDL_COUNT_DEFAULT;
    l.rxDataCount = MWX_RX_DATA_COUNT_DEFAULT;
    l.rxMcuCount = 0;
    l.rxEventCount = MWX_RX_EVENT_COUNT_DEFAULT;

    if (t == MWX_HW_MT7925) {
        /* P10-1e: Connac3 (MT7925) ring layout.
         * OpenBSD mwx_dma_alloc: TX MCU ring base 0xd43f0, rxq (0xd4520) +
         * rxfwdlq (0xd4500), no separate rxmcuq/WA ring.
         * Linux mt792x_dma.c mt7925_dma_prefetch_setup(): RX0..3 depth 4,
         * TX0..3 depth 0x10, TX15/16 depth 4. */
        l.txMcuRingBase = MWX_TX_RING_BASE_REG +
                          MWX_TXQ_MCU_WM_MT7925 * MWX_DMA_RING_STRIDE;
        l.rxEventRingBase = MWX_RX_EVENT_RING_BASE_REG;
        l.rxDataRingBase = MWX_RX_DATA_RING_BASE_REG;
        l.rxWaRingBase = 0;             /* no MCU-WA / tx_done ring */
        l.txDataCount = MWX_TX_DATA_COUNT_MT7925;
        l.txMcuCount = MWX_TX_MCU_COUNT_MT7925;
        l.txFwdlCount = MWX_TX_FWDL_COUNT_MT7925;
        l.rxDataCount = MWX_RX_DATA_COUNT_MT7925;
        l.rxEventCount = MWX_RX_EVENT_COUNT_MT7925;
        l.rxMcuCount = 0;
        l.hasMcuWaRing = false;
        l.wm2IrqEnabled = false;        /* MT7925 IRQ mask has no WM2 bit */
        l.rxEventSharedWithTxDone = false;
        mwxDmaAddPrefetchD(&l, 0, 0, 0x0000, MWX_PREFETCH_DEPTH);
        mwxDmaAddPrefetchD(&l, 0, 1, 0x0040, MWX_PREFETCH_DEPTH);
        mwxDmaAddPrefetchD(&l, 0, 2, 0x0080, MWX_PREFETCH_DEPTH);
        mwxDmaAddPrefetchD(&l, 0, 3, 0x00c0, MWX_PREFETCH_DEPTH);
        mwxDmaAddPrefetchD(&l, 1, 0, 0x0100, MWX_PREFETCH_DEPTH_TX16);
        mwxDmaAddPrefetchD(&l, 1, 1, 0x0200, MWX_PREFETCH_DEPTH_TX16);
        mwxDmaAddPrefetchD(&l, 1, 2, 0x0300, MWX_PREFETCH_DEPTH_TX16);
        mwxDmaAddPrefetchD(&l, 1, 3, 0x0400, MWX_PREFETCH_DEPTH_TX16);
        mwxDmaAddPrefetchD(&l, 1, 15, 0x0500, MWX_PREFETCH_DEPTH);
        mwxDmaAddPrefetchD(&l, 1, 16, 0x0540, MWX_PREFETCH_DEPTH);
    } else if (t == MWX_HW_MT7902) {
        l.txMcuRingBase = MWX_TX_RING_BASE_REG +
                          MWX_TXQ_MCU_WM_MT7902 * MWX_DMA_RING_STRIDE;
        l.rxEventCount = MWX_RX_EVENT_COUNT_MT7902;
        l.rxMcuCount = 0;
        l.hasMcuWaRing = false;
        l.wm2IrqEnabled = false;
        l.rxEventSharedWithTxDone = true;
        /* Linux mt792x_dma_prefetch() is_mt7902 branch. */
        mwxDmaAddPrefetch(&l, 0, 0, 0x0000);
        mwxDmaAddPrefetch(&l, 0, 1, 0x0040);
        mwxDmaAddPrefetch(&l, 0, 2, 0x0080);
        mwxDmaAddPrefetch(&l, 0, 3, 0x00c0);
        mwxDmaAddPrefetch(&l, 1, 0, 0x0100);
        mwxDmaAddPrefetch(&l, 1, 1, 0x0140);
        mwxDmaAddPrefetch(&l, 1, 2, 0x0180);
        mwxDmaAddPrefetch(&l, 1, 3, 0x01c0);
        mwxDmaAddPrefetch(&l, 1, 4, 0x0200);
        mwxDmaAddPrefetch(&l, 1, 5, 0x0240);
        mwxDmaAddPrefetch(&l, 1, 6, 0x0280);
        mwxDmaAddPrefetch(&l, 1, 15, 0x02c0);
        mwxDmaAddPrefetch(&l, 1, 16, 0x0300);
    } else {
        l.txMcuRingBase = MWX_TX_RING_BASE_REG +
                          MWX_TXQ_MCU_WM_DEFAULT * MWX_DMA_RING_STRIDE;
        l.rxEventCount = MWX_RX_EVENT_COUNT_DEFAULT;
        l.rxMcuCount = MWX_RX_MCU_COUNT_DEFAULT;
        l.hasMcuWaRing = true;
        l.wm2IrqEnabled = true;
        l.rxEventSharedWithTxDone = false;
        /* Linux mt792x_dma_prefetch() else branch (MT7921/7920/7922). */
        mwxDmaAddPrefetch(&l, 0, 0, 0x0000);
        mwxDmaAddPrefetch(&l, 0, 2, 0x0040);
        mwxDmaAddPrefetch(&l, 0, 3, 0x0080);
        mwxDmaAddPrefetch(&l, 0, 4, 0x00c0);
        mwxDmaAddPrefetch(&l, 0, 5, 0x0100);
        mwxDmaAddPrefetch(&l, 1, 0, 0x0140);
        mwxDmaAddPrefetch(&l, 1, 1, 0x0180);
        mwxDmaAddPrefetch(&l, 1, 2, 0x01c0);
        mwxDmaAddPrefetch(&l, 1, 3, 0x0200);
        mwxDmaAddPrefetch(&l, 1, 4, 0x0240);
        mwxDmaAddPrefetch(&l, 1, 5, 0x0280);
        mwxDmaAddPrefetch(&l, 1, 6, 0x02c0);
        mwxDmaAddPrefetch(&l, 1, 16, 0x0340);
        mwxDmaAddPrefetch(&l, 1, 17, 0x0380);
    }
    return l;
}

#endif /* MwxDmaLayout_h */
