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

static void checkDefault(enum MwxHwType t)
{
    struct MwxDmaLayout l = mwxDmaLayout(t);
    assert(l.txMcuRingBase == 0xd4410);
    assert(l.txMcuRingBase == MWX_TX_RING_BASE_REG + 17 * 0x10);
    assert(l.rxEventRingBase == 0xd4500);
    assert(l.rxDataRingBase == 0xd4520);
    assert(l.rxWaRingBase == 0xd4540);
    assert(l.rxEventCount == 16);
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
    printf("MWX_DMALAYOUT_TEST_OK\n");
    return 0;
}
