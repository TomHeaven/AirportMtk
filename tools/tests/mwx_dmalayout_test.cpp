#include <cassert>
#include <cstdio>
#include "kext/AirportMtk7922/hal_mwx/MwxDmaLayout.h"

static void expectEntry(const struct MwxDmaLayout &l, unsigned idx,
                        uint8_t isTx, uint8_t ring, uint16_t base)
{
    assert(idx < l.prefetchCount);
    assert(l.prefetch[idx].isTx == isTx);
    assert(l.prefetch[idx].ring == ring);
    assert(l.prefetch[idx].base == base);
}

static void expectEntryD(const struct MwxDmaLayout &l, unsigned idx,
                         uint8_t isTx, uint8_t ring, uint16_t base,
                         uint8_t depth)
{
    expectEntry(l, idx, isTx, ring, base);
    assert(l.prefetch[idx].depth == depth);
}

static void checkDefault(enum MwxHwType t)
{
    struct MwxDmaLayout l = mwxDmaLayout(t);
    assert(l.txMcuRingBase == 0xd4410);
    assert(l.txMcuRingBase == MWX_TX_RING_BASE_REG + 17 * 0x10);
    assert(l.rxEventRingBase == 0xd4500);
    assert(l.rxDataRingBase == 0xd4520);
    assert(l.rxWaRingBase == 0xd4540);
    assert(l.rxEventCount == 16);
    assert(l.txDataCount == 256 && l.txMcuCount == 256 &&
           l.txFwdlCount == 16 && l.rxDataCount == 1024 &&
           l.rxMcuCount == 256);
    assert(l.hasMcuWaRing);
    assert(l.wm2IrqEnabled);
    assert(!l.rxEventSharedWithTxDone);
    assert(l.prefetchCount == 14);
    expectEntry(l, 0, 0, 0, 0x0000);
    expectEntry(l, 1, 0, 2, 0x0040);
    expectEntry(l, 2, 0, 3, 0x0080);
    expectEntry(l, 3, 0, 4, 0x00c0);
    expectEntry(l, 4, 0, 5, 0x0100);
    expectEntry(l, 5, 1, 0, 0x0140);
    expectEntry(l, 10, 1, 5, 0x0280);
    expectEntry(l, 11, 1, 6, 0x02c0);
    expectEntry(l, 12, 1, 16, 0x0340);
    expectEntry(l, 13, 1, 17, 0x0380);
}

int main()
{
    checkDefault(MWX_HW_MT7922);
    checkDefault(MWX_HW_MT7921);
    checkDefault(MWX_HW_MT7920);

    struct MwxDmaLayout l = mwxDmaLayout(MWX_HW_MT7902);
    assert(l.txMcuRingBase == 0xd43f0);
    assert(l.txMcuRingBase == MWX_TX_RING_BASE_REG + 15 * 0x10);
    assert(l.rxEventRingBase == 0xd4500);
    assert(l.rxDataRingBase == 0xd4520);
    assert(l.rxEventCount == 512);
    assert(l.txDataCount == 256 && l.txMcuCount == 256 &&
           l.txFwdlCount == 16 && l.rxDataCount == 1024 &&
           l.rxMcuCount == 0);
    assert(!l.hasMcuWaRing);
    assert(!l.wm2IrqEnabled);
    assert(l.rxEventSharedWithTxDone);
    assert(l.prefetchCount == 13);
    expectEntry(l, 0, 0, 0, 0x0000);
    expectEntry(l, 1, 0, 1, 0x0040);
    expectEntry(l, 2, 0, 2, 0x0080);
    expectEntry(l, 3, 0, 3, 0x00c0);
    expectEntry(l, 4, 1, 0, 0x0100);
    expectEntry(l, 10, 1, 6, 0x0280);
    expectEntry(l, 11, 1, 15, 0x02c0);
    expectEntry(l, 12, 1, 16, 0x0300);
    for (unsigned i = 0; i < l.prefetchCount; i++) {
        if (l.prefetch[i].isTx)
            assert(l.prefetch[i].ring != 17);
        else
            assert(l.prefetch[i].ring <= 3);
    }
    struct MwxDmaLayout m25 = mwxDmaLayout(MWX_HW_MT7925);
    assert(m25.txMcuRingBase == 0xd43f0);
    assert(m25.txMcuRingBase == MWX_TX_RING_BASE_REG + 15 * 0x10);
    assert(m25.rxEventRingBase == 0xd4500);
    assert(m25.rxDataRingBase == 0xd4520);
    assert(m25.rxWaRingBase == 0);
    assert(m25.txDataCount == 2048 && m25.txMcuCount == 256 &&
           m25.txFwdlCount == 128 && m25.rxDataCount == 1536 &&
           m25.rxEventCount == 512 && m25.rxMcuCount == 0);
    assert(!m25.hasMcuWaRing);
    assert(!m25.wm2IrqEnabled);
    assert(!m25.rxEventSharedWithTxDone);
    assert(m25.prefetchCount == 10);
    expectEntryD(m25, 0, 0, 0, 0x0000, 0x4);
    expectEntryD(m25, 1, 0, 1, 0x0040, 0x4);
    expectEntryD(m25, 2, 0, 2, 0x0080, 0x4);
    expectEntryD(m25, 3, 0, 3, 0x00c0, 0x4);
    expectEntryD(m25, 4, 1, 0, 0x0100, 0x10);
    expectEntryD(m25, 5, 1, 1, 0x0200, 0x10);
    expectEntryD(m25, 6, 1, 2, 0x0300, 0x10);
    expectEntryD(m25, 7, 1, 3, 0x0400, 0x10);
    expectEntryD(m25, 8, 1, 15, 0x0500, 0x4);
    expectEntryD(m25, 9, 1, 16, 0x0540, 0x4);
    // Existing Connac2 layouts still use depth 4 for every entry.
    struct MwxDmaLayout c2 = mwxDmaLayout(MWX_HW_MT7922);
    for (unsigned i = 0; i < c2.prefetchCount; i++)
        assert(c2.prefetch[i].depth == 0x4);
    struct MwxDmaLayout l902 = mwxDmaLayout(MWX_HW_MT7902);
    for (unsigned i = 0; i < l902.prefetchCount; i++)
        assert(l902.prefetch[i].depth == 0x4);

    printf("MWX_DMALAYOUT_TEST_OK\n");
    return 0;
}
