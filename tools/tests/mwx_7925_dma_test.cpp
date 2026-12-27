#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Dma.h"

int main()
{
    // Register addresses (Linux mt792x_regs.h / mt7925_regs.h + OpenBSD).
    assert(MWX7925_WFDMA0_BASE == 0xd4000u);
    assert(MWX7925_WFDMA0_GLO_CFG == 0xd4208u);
    assert(MWX7925_WFDMA0_HOST_INT_ENA == 0xd4204u);
    assert(MWX7925_WFDMA0_RST_DTX_PTR == 0xd420cu);
    assert(MWX7925_WFDMA0_RST_DRX_PTR == 0xd4280u);
    assert(MWX7925_WFDMA0_INT_RX_PRI == 0xd4298u);
    assert(MWX7925_WFDMA0_INT_TX_PRI == 0xd429cu);
    assert(MWX7925_WFDMA0_PRI_DLY_INT_CFG0 == 0xd42f0u);
    assert(MWX7925_WFDMA0_TX_RING_EXT_CTRL(0) == 0xd4600u);
    assert(MWX7925_WFDMA0_TX_RING_EXT_CTRL(15) == 0xd463cu);
    assert(MWX7925_WFDMA0_TX_RING_EXT_CTRL(16) == 0xd4640u);
    assert(MWX7925_WFDMA0_RX_RING_EXT_CTRL(0) == 0xd4680u);
    assert(MWX7925_WFDMA0_RX_RING_EXT_CTRL(3) == 0xd468cu);
    assert(MWX7925_UWFDMA0_GLO_CFG_EXT1 == 0x7c0242b4u);
    assert(MWX7925_WFDMA_DUMMY_CR == 0x54000120u);
    assert(MWX7925_PCIE_MAC_INT_ENABLE == 0x10188u);

    // WFDMA GLO_CFG bits for MT7925 (Linux non-MT7928 branch).
    assert(MWX7925_WFDMA0_GLO_CFG_ENABLE_BITS == 0x5020b870u);
    assert(MWX7925_WFDMA0_GLO_CFG_DMA_EN_BITS == 0x5u);
    assert(MWX7925_WFDMA0_GLO_CFG_DMA_BUSY_BITS == 0xau);
    assert(MWX7925_WFDMA0_TX_RING0_EXT_CTRL_INIT == 0x4u);

    // IRQ mask: Linux MT7925_INT_TX_DONE_ALL (0x0e07fff0, includes ENA17)
    // | RX_DONE_ALL (0x5) | MCU_CMD (bit29) = 0x2e07fff5.
    assert(MWX7925_INT_TX_DONE_ALL == 0x0e07fff0u);
    assert(mwx7925DmaIrqMask() == 0x2e07fff5u);

    // Ring layout: Linux mt7925_dma_layout + mt7925_mt7925.h sizes.
    struct Mwx7925DmaLayout l = mwx7925DmaLayout();
    assert(l.txData.regBase == 0xd4300u && l.txData.qid == 0 &&
           l.txData.count == 2048);
    assert(l.txMcu.regBase == 0xd43f0u && l.txMcu.qid == 15 &&
           l.txMcu.count == 256);
    assert(l.txMcu.regBase ==
           MWX7925_TX_DATA_RING_BASE + 15 * MWX7925_DMA_RING_STRIDE);
    assert(l.txFwdl.regBase == 0xd4400u && l.txFwdl.qid == 16 &&
           l.txFwdl.count == 128);
    assert(l.rxEvent.regBase == 0xd4500u && l.rxEvent.qid == 0 &&
           l.rxEvent.count == 512);
    assert(l.rxData.regBase == 0xd4520u && l.rxData.qid == 2 &&
           l.rxData.count == 1536);
    assert(l.rxData.regBase ==
           MWX7925_RX_EVENT_RING_BASE + 2 * MWX7925_DMA_RING_STRIDE);
    assert(MWX7925_DMA_DESC_BASE_OFS == 0 && MWX7925_DMA_RING_SIZE_OFS == 4 &&
           MWX7925_DMA_CPU_IDX_OFS == 8 && MWX7925_DMA_DMA_IDX_OFS == 12);

    // Ordered DMA enable plan (21 operations).
    struct Mwx7925DmaOp ops[24];
    memset(ops, 0xee, sizeof(ops));
    assert(mwx7925DmaInitOps(0, 0) == 21);
    assert(mwx7925DmaInitOps(ops, 0) == 21);
    assert((ops[0].val & 0xffu) == 0xee); /* cap 0 leaves buffer untouched */
    assert(mwx7925DmaInitOps(ops, 24) == 21);
    // Prefetch table identical to mt7925_dma_prefetch_setup + layout test.
    struct { uint8_t tx; uint8_t ring; uint32_t val; } pf[10] = {
        {0, 0, 0x00000004u}, {0, 1, 0x00400004u},
        {0, 2, 0x00800004u}, {0, 3, 0x00c00004u},
        {1, 0, 0x01000010u}, {1, 1, 0x02000010u},
        {1, 2, 0x03000010u}, {1, 3, 0x04000010u},
        {1, 15, 0x05000004u}, {1, 16, 0x05400004u},
    };
    for (unsigned i = 0; i < 10; i++) {
        uint32_t reg = pf[i].tx ?
            MWX7925_WFDMA0_TX_RING_EXT_CTRL(pf[i].ring) :
            MWX7925_WFDMA0_RX_RING_EXT_CTRL(pf[i].ring);
        assert(ops[i].kind == MWX7925_DMA_OP_WRITE);
        assert(ops[i].reg == reg && ops[i].mask == 0);
        assert(ops[i].val == pf[i].val);
    }
    assert(ops[10].kind == MWX7925_DMA_OP_WRITE &&
           ops[10].reg == 0xd420cu && ops[10].val == 0xffffffffu);
    assert(ops[11].kind == MWX7925_DMA_OP_WRITE &&
           ops[11].reg == 0xd4280u && ops[11].val == 0xffffffffu);
    assert(ops[12].kind == MWX7925_DMA_OP_WRITE &&
           ops[12].reg == 0xd42f0u && ops[12].val == 0);
    assert(ops[13].kind == MWX7925_DMA_OP_SET &&
           ops[13].reg == 0xd4208u && ops[13].val == 0x5020b870u);
    assert(ops[14].kind == MWX7925_DMA_OP_SET &&
           ops[14].reg == 0xd4208u && ops[14].val == 0x5u);
    assert(ops[15].kind == MWX7925_DMA_OP_SET &&
           ops[15].reg == 0x7c0242b4u && ops[15].val == (1u << 28));
    assert(ops[16].kind == MWX7925_DMA_OP_SET &&
           ops[16].reg == 0xd4298u && ops[16].val == 0x0f00u);
    assert(ops[17].kind == MWX7925_DMA_OP_SET &&
           ops[17].reg == 0xd429cu && ops[17].val == 0x7f00u);
    assert(ops[18].kind == MWX7925_DMA_OP_SET &&
           ops[18].reg == 0x54000120u && ops[18].val == 0x2u);
    assert(ops[19].kind == MWX7925_DMA_OP_WRITE &&
           ops[19].reg == 0xd4204u && ops[19].val == 0x2e07fff5u);
    assert(ops[20].kind == MWX7925_DMA_OP_SET &&
           ops[20].reg == 0xd41f4u && ops[20].val == 0x1u);
    // Partial fill writes only the first ops.
    struct Mwx7925DmaOp part[5];
    memset(part, 0xee, sizeof(part));
    assert(mwx7925DmaInitOps(part, 5) == 21);
    assert(part[0].val == 0x00000004u && part[4].val == 0x01000010u);
    assert(part[4].reg == MWX7925_WFDMA0_TX_RING_EXT_CTRL(0));

    printf("MWX_7925_DMA_TEST_OK\n");
    return 0;
}
