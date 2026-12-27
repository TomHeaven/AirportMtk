/*
 * Mwx7925Dma.h — P10 Connac3 (MT7925) DMA / WFDMA bring-up helpers.
 *
 * Cross-checked against Linux mt792x_dma.c (mt7925_dma_prefetch_setup,
 * mt7925_wfdma_setup, mt792x_dma_enable, mt792x_dma_alloc_queues),
 * mt7925_pci.c (mt7925_dma_layout), mt7925_mt7925.h (ring sizes/qids),
 * mt792x_regs.h and OpenBSD if_mwx.c (mwx_dma_enable MT7925 branch).
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Dma_h
#define Mwx7925Dma_h

#include <stdint.h>
#include <stdbool.h>
#include "Mwx7925Reg.h"

/* ---- WFDMA / MCU registers (Linux mt792x_regs.h offsets) -------------- */
#define MWX7925_WFDMA0_BASE                 0xd4000u
#define MWX7925_WFDMA0_RST                  0xd4100u
#define MWX7925_MCU2HOST_SW_INT_ENA         0xd41f4u
#define MWX7925_WFDMA0_HOST_INT_STA         0xd4200u
#define MWX7925_WFDMA0_HOST_INT_ENA         0xd4204u
#define MWX7925_WFDMA0_GLO_CFG              0xd4208u
#define MWX7925_WFDMA0_RST_DTX_PTR          0xd420cu
#define MWX7925_WFDMA0_RST_DRX_PTR          0xd4280u
#define MWX7925_WFDMA0_INT_RX_PRI           0xd4298u
#define MWX7925_WFDMA0_INT_TX_PRI           0xd429cu
#define MWX7925_WFDMA0_GLO_CFG_EXT0         0xd42b0u
#define MWX7925_WFDMA0_PRI_DLY_INT_CFG0     0xd42f0u
#define MWX7925_WFDMA0_TX_RING0_EXT_CTRL    0xd4600u
#define MWX7925_WFDMA0_RX_RING0_EXT_CTRL    0xd4680u
#define MWX7925_UWFDMA0_GLO_CFG_EXT1        0x7c0242b4u
#define MWX7925_WFDMA_DUMMY_CR              0x54000120u
#define MWX7925_PCIE_MAC_INT_ENABLE         0x10188u

/* ---- WFDMA bit fields (Linux mt792x_regs.h / mt7925_regs.h) ----------- */
#define MWX7925_WFDMA0_GLO_CFG_TX_DMA_EN            (1u << 0)
#define MWX7925_WFDMA0_GLO_CFG_TX_DMA_BUSY          (1u << 1)
#define MWX7925_WFDMA0_GLO_CFG_RX_DMA_EN            (1u << 2)
#define MWX7925_WFDMA0_GLO_CFG_RX_DMA_BUSY          (1u << 3)
#define MWX7925_WFDMA0_GLO_CFG_TX_WB_DDONE          (1u << 6)
#define MWX7925_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN   (1u << 12)
#define MWX7925_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN (1u << 15)
#define MWX7925_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2   (1u << 21)
#define MWX7925_WFDMA0_GLO_CFG_OMIT_TX_INFO         (1u << 28)
#define MWX7925_WFDMA0_GLO_CFG_CLK_GAT_DIS          (1u << 30)
#define MWX7925_WFDMA0_GLO_CFG_FIFO_DIS_CHECK       (1u << 11)
#define MWX7925_WFDMA0_GLO_CFG_RX_WB_DDONE          (1u << 13)
#define MWX7925_WFDMA0_GLO_CFG_DMA_SIZE_MASK(x)     (((uint32_t)(x) & 3u) << 4)

/* Linux mt792x_dma_enable() non-MT7928 branch (applies to MT7925). */
#define MWX7925_WFDMA0_GLO_CFG_ENABLE_BITS ( \
    MWX7925_WFDMA0_GLO_CFG_TX_WB_DDONE | \
    MWX7925_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN | \
    MWX7925_WFDMA0_GLO_CFG_CLK_GAT_DIS | \
    MWX7925_WFDMA0_GLO_CFG_OMIT_TX_INFO | \
    MWX7925_WFDMA0_GLO_CFG_DMA_SIZE_MASK(3) | \
    MWX7925_WFDMA0_GLO_CFG_FIFO_DIS_CHECK | \
    MWX7925_WFDMA0_GLO_CFG_RX_WB_DDONE | \
    MWX7925_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN | \
    MWX7925_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2)

#define MWX7925_WFDMA0_GLO_CFG_DMA_EN_BITS  \
    (MWX7925_WFDMA0_GLO_CFG_TX_DMA_EN | MWX7925_WFDMA0_GLO_CFG_RX_DMA_EN)
#define MWX7925_WFDMA0_GLO_CFG_DMA_BUSY_BITS \
    (MWX7925_WFDMA0_GLO_CFG_TX_DMA_BUSY | MWX7925_WFDMA0_GLO_CFG_RX_DMA_BUSY)

#define MWX7925_UWFDMA0_GLO_CFG_EXT1_BIT28  (1u << 28)
#define MWX7925_WFDMA0_INT_RX_PRI_VAL       0x0f00u
#define MWX7925_WFDMA0_INT_TX_PRI_VAL       0x7f00u
#define MWX7925_WFDMA_RST_PTR_ALL           0xffffffffu
#define MWX7925_WFDMA_NEED_REINIT           (1u << 1)
#define MWX7925_MCU_CMD_WAKE_RX_PCIE        (1u << 0)
#define MWX7925_PCIE_MAC_INT_ENABLE_ALL     0xffu
/* Linux mt792x_dma_alloc_queues() seeds TX ring0 ext ctrl; prefetch wins. */
#define MWX7925_WFDMA0_TX_RING0_EXT_CTRL_INIT 0x4u

/* ---- ring register layout --------------------------------------------- */
#define MWX7925_DMA_RING_STRIDE             0x10u
#define MWX7925_DMA_DESC_BASE_OFS           0x0u
#define MWX7925_DMA_RING_SIZE_OFS           0x4u
#define MWX7925_DMA_CPU_IDX_OFS             0x8u
#define MWX7925_DMA_DMA_IDX_OFS             0xcu

#define MWX7925_RX_EVENT_RING_BASE          0xd4500u  /* Linux rx_mcu ring0 */
#define MWX7925_TXQ_BAND0                   0u
#define MWX7925_TXQ_MCU_WM                  15u
#define MWX7925_TXQ_FWDL                    16u
#define MWX7925_RXQ_MCU_WM                  0u
#define MWX7925_RXQ_MCU_WM2                 1u        /* tx done (MT7928) */
#define MWX7925_RXQ_BAND0                   2u

/* Linux mt7925_mt7925.h ring sizes (MT7925). */
#define MWX7925_TX_RING_SIZE                2048u
#define MWX7925_TX_MCU_RING_SIZE            256u
#define MWX7925_TX_FWDL_RING_SIZE           128u
#define MWX7925_RX_RING_SIZE                1536u
#define MWX7925_RX_MCU_RING_SIZE            512u

#define MWX7925_WFDMA0_TX_RING_EXT_CTRL(ring) \
    (MWX7925_WFDMA0_TX_RING0_EXT_CTRL + (uint32_t)(ring) * 4u)
#define MWX7925_WFDMA0_RX_RING_EXT_CTRL(ring) \
    (MWX7925_WFDMA0_RX_RING0_EXT_CTRL + (uint32_t)(ring) * 4u)

struct Mwx7925DmaRing {
    uint32_t regBase;   /* absolute BAR/register-space base of ring regs */
    uint8_t qid;        /* hardware queue index */
    uint16_t count;     /* descriptor count */
};

struct Mwx7925DmaLayout {
    struct Mwx7925DmaRing txData;
    struct Mwx7925DmaRing txMcu;
    struct Mwx7925DmaRing txFwdl;
    struct Mwx7925DmaRing rxEvent;  /* Linux rx_mcu (RXQ_MCU_WM) */
    struct Mwx7925DmaRing rxData;
};

static inline struct Mwx7925DmaLayout
mwx7925DmaLayout(void)
{
    struct Mwx7925DmaLayout l;
    l.txData.regBase = MWX7925_TX_DATA_RING_BASE;
    l.txData.qid = MWX7925_TXQ_BAND0;
    l.txData.count = MWX7925_TX_RING_SIZE;
    l.txMcu.regBase = MWX7925_TX_MCU_RING_BASE;
    l.txMcu.qid = MWX7925_TXQ_MCU_WM;
    l.txMcu.count = MWX7925_TX_MCU_RING_SIZE;
    l.txFwdl.regBase = MWX7925_TX_FWDL_RING_BASE;
    l.txFwdl.qid = MWX7925_TXQ_FWDL;
    l.txFwdl.count = MWX7925_TX_FWDL_RING_SIZE;
    l.rxEvent.regBase = MWX7925_RX_EVENT_RING_BASE;
    l.rxEvent.qid = MWX7925_RXQ_MCU_WM;
    l.rxEvent.count = MWX7925_RX_MCU_RING_SIZE;
    l.rxData.regBase = MWX7925_RX_DATA_RING_BASE;
    l.rxData.qid = MWX7925_RXQ_BAND0;
    l.rxData.count = MWX7925_RX_RING_SIZE;
    return l;
}

static inline uint32_t
mwx7925DmaIrqMask(void)
{
    return MWX7925_INT_RX_DONE_ALL | MWX7925_INT_TX_DONE_ALL |
           MWX7925_INT_MCU_CMD;
}

/* ---- ordered DMA enable operations (Linux mt792x_dma_enable) --------- */
enum Mwx7925DmaOpKind {
    MWX7925_DMA_OP_WRITE = 0,   /* reg = val */
    MWX7925_DMA_OP_SET = 1,     /* reg |= val */
    MWX7925_DMA_OP_RMW = 2      /* reg = (reg & ~mask) | val */
};

struct Mwx7925DmaOp {
    uint8_t kind;
    uint32_t reg;
    uint32_t mask;
    uint32_t val;
};

/*
 * Fill ops[0..cap) with the MT7925 DMA enable sequence and return the
 * total number of operations (21).  Passing ops == 0 or cap == 0 only
 * returns the count.  Prefetch writes come first (Linux
 * mt7925_dma_prefetch_setup), then RST_DTX_PTR / RST_DRX_PTR, PRI_DLY,
 * GLO_CFG setup + DMA enable, mt7925_wfdma_setup (UWFDMA0 EXT1 bit28,
 * INT_RX/TX_PRI), NEED_REINIT, HOST_INT_ENA = irq mask, and
 * MCU2HOST_SW_INT_ENA WAKE_RX_PCIE.
 */
static inline uint32_t
mwx7925DmaInitOps(struct Mwx7925DmaOp *ops, uint32_t cap)
{
    uint32_t n = 0;
#define MWX7925_ADD_OP(k, r, m, v) do { \
        if (ops != 0 && n < cap) { \
            ops[n].kind = (uint8_t)(k); \
            ops[n].reg = (r); \
            ops[n].mask = (m); \
            ops[n].val = (v); \
        } \
        n++; \
    } while (0)

    /* prefetch: RX0..3 depth 4, TX0..3 depth 0x10, TX15/16 depth 4 */
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_RX_RING_EXT_CTRL(0), 0, (0x0000u << 16) | 0x4u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_RX_RING_EXT_CTRL(1), 0, (0x0040u << 16) | 0x4u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_RX_RING_EXT_CTRL(2), 0, (0x0080u << 16) | 0x4u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_RX_RING_EXT_CTRL(3), 0, (0x00c0u << 16) | 0x4u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(0), 0, (0x0100u << 16) | 0x10u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(1), 0, (0x0200u << 16) | 0x10u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(2), 0, (0x0300u << 16) | 0x10u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(3), 0, (0x0400u << 16) | 0x10u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(15), 0, (0x0500u << 16) | 0x4u);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE,
        MWX7925_WFDMA0_TX_RING_EXT_CTRL(16), 0, (0x0540u << 16) | 0x4u);

    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE, MWX7925_WFDMA0_RST_DTX_PTR, 0,
                   MWX7925_WFDMA_RST_PTR_ALL);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE, MWX7925_WFDMA0_RST_DRX_PTR, 0,
                   MWX7925_WFDMA_RST_PTR_ALL);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE, MWX7925_WFDMA0_PRI_DLY_INT_CFG0, 0, 0);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_WFDMA0_GLO_CFG, 0,
                   MWX7925_WFDMA0_GLO_CFG_ENABLE_BITS);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_WFDMA0_GLO_CFG, 0,
                   MWX7925_WFDMA0_GLO_CFG_DMA_EN_BITS);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_UWFDMA0_GLO_CFG_EXT1, 0,
                   MWX7925_UWFDMA0_GLO_CFG_EXT1_BIT28);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_WFDMA0_INT_RX_PRI, 0,
                   MWX7925_WFDMA0_INT_RX_PRI_VAL);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_WFDMA0_INT_TX_PRI, 0,
                   MWX7925_WFDMA0_INT_TX_PRI_VAL);
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_WFDMA_DUMMY_CR, 0,
                   MWX7925_WFDMA_NEED_REINIT);
    MWX7925_ADD_OP(MWX7925_DMA_OP_WRITE, MWX7925_WFDMA0_HOST_INT_ENA, 0,
                   mwx7925DmaIrqMask());
    MWX7925_ADD_OP(MWX7925_DMA_OP_SET, MWX7925_MCU2HOST_SW_INT_ENA, 0,
                   MWX7925_MCU_CMD_WAKE_RX_PCIE);
#undef MWX7925_ADD_OP
    return n;
}

#endif /* Mwx7925Dma_h */
