/*
 * Mwx7925Reg.h — P10 Connac3 (MT7925) register map / constants.
 *
 * Ported from OpenBSD sys/dev/pci/if_mwxreg.h and the mt7925_fixed_map table
 * in if_mwx.c (2026-12-26 snapshot in .tmp/ref/openbsd-mwx).  Header-only and
 * kernel-independent so host unit tests can pin the mapping against the
 * reference values.  Not wired into MtkMwx yet (P10-1c host-testable step).
 */
#ifndef Mwx7925Reg_h
#define Mwx7925Reg_h

#include <stdint.h>
#include <stdbool.h>

/* Register mapping (OpenBSD mwx_reg_addr: MT7925 low_limit = 0x200000) */
#define MWX7925_REG_LOW_LIMIT          0x200000u

struct Mwx7925RegMapEntry {
    uint32_t phys;      /* firmware-visible physical address */
    uint32_t maps;      /* BAR-relative mapped address */
    uint32_t size;
};

static const struct Mwx7925RegMapEntry mwx7925FixedMap[] = {
    { 0x830c0000, 0x000000, 0x0001000 },
    { 0x54000000, 0x002000, 0x0001000 },
    { 0x55000000, 0x003000, 0x0001000 },
    { 0x56000000, 0x004000, 0x0001000 },
    { 0x57000000, 0x005000, 0x0001000 },
    { 0x58000000, 0x006000, 0x0001000 },
    { 0x59000000, 0x007000, 0x0001000 },
    { 0x820c0000, 0x008000, 0x0004000 },
    { 0x820c8000, 0x00c000, 0x0002000 },
    { 0x820cc000, 0x00e000, 0x0002000 },
    { 0x74030000, 0x010000, 0x0001000 },
    { 0x820e0000, 0x020000, 0x0000400 },
    { 0x820e1000, 0x020400, 0x0000200 },
    { 0x820e2000, 0x020800, 0x0000400 },
    { 0x820e3000, 0x020c00, 0x0000400 },
    { 0x820e4000, 0x021000, 0x0000400 },
    { 0x820e5000, 0x021400, 0x0000800 },
    { 0x820ce000, 0x021c00, 0x0000200 },
    { 0x820e7000, 0x021e00, 0x0000200 },
    { 0x820cf000, 0x022000, 0x0001000 },
    { 0x820e9000, 0x023400, 0x0000200 },
    { 0x820ea000, 0x024000, 0x0000200 },
    { 0x820eb000, 0x024200, 0x0000400 },
    { 0x820ec000, 0x024600, 0x0000200 },
    { 0x820ed000, 0x024800, 0x0000800 },
    { 0x820ca000, 0x026000, 0x0002000 },
    { 0x820d0000, 0x030000, 0x0010000 },
    { 0x40000000, 0x070000, 0x0010000 },
    { 0x00400000, 0x080000, 0x0010000 },
    { 0x00410000, 0x090000, 0x0010000 },
    { 0x820f0000, 0x0a0000, 0x0000400 },
    { 0x820f1000, 0x0a0600, 0x0000200 },
    { 0x820f2000, 0x0a0800, 0x0000400 },
    { 0x820f3000, 0x0a0c00, 0x0000400 },
    { 0x820f4000, 0x0a1000, 0x0000400 },
    { 0x820f5000, 0x0a1400, 0x0000800 },
    { 0x820f7000, 0x0a1e00, 0x0000200 },
    { 0x820f9000, 0x0a3400, 0x0000200 },
    { 0x820fa000, 0x0a4000, 0x0000200 },
    { 0x820fb000, 0x0a4200, 0x0000400 },
    { 0x820fc000, 0x0a4600, 0x0000200 },
    { 0x820fd000, 0x0a4800, 0x0000800 },
    { 0x820c4000, 0x0a8000, 0x0004000 },
    { 0x820b0000, 0x0ae000, 0x0001000 },
    { 0x80020000, 0x0b0000, 0x0010000 },
    { 0x81020000, 0x0c0000, 0x0010000 },
    { 0x7c020000, 0x0d0000, 0x0010000 },
    { 0x7c060000, 0x0e0000, 0x0010000 },
    { 0x7c000000, 0x0f0000, 0x0010000 },
    { 0x70020000, 0x1f0000, 0x0010000 },
    { 0x7c500000, 0x060000, 0x2000000 },
};

/* L1 remap window (OpenBSD mt7925_map_reg_l1) */
#define MWX7925_HIF_REMAP_L1           0x155024u
#define MWX7925_HIF_REMAP_L1_MASK      0xffff0000u
#define MWX7925_HIF_REMAP_L1_SHIFT     16u
#define MWX7925_HIF_REMAP_BASE_L1      0x130000u
#define MWX7925_HIF_REG_OFFSET(x)      ((x) & 0xffffu)
#define MWX7925_HIF_REG_BASE(x)        (((x) >> 16) & 0xffffu)

/* MT7925 key register / resource constants (if_mwxreg.h) */
#define MWX7925_MDP_BASE               0x820cc800u
#define MWX7925_MDP_DCR0               0x820cc800u
#define MWX7925_MDP_DCR1               0x820cc804u
#define MWX7925_WTBL_UPDATE            0x820d4380u
#define MWX7925_WTBL_UPDATE_WLAN_IDX_MASK    0x00000fffu
#define MWX7925_WTBL_UPDATE_ADM_COUNT_CLEAR  (1u << 14)
#define MWX7925_WFSYS_SW_RST_B         0x7c000140u
#define MWX7925_MCU_RXD_BASE_SIZE      32u
#define MWX7925_RNR_SCAN_MAX_BSSIDS    10u
#define MT_HW_EMI_CTL                  0x18011100u
#define MT_HW_EMI_CTL_SLPPROT_EN       (1u << 1)

/* DMA rings (OpenBSD mwx_dma_alloc MT7925 branch: TX MCU ring base 0xd43f0;
 * no separate rxmcuq ring is allocated). */
#define MWX7925_TX_DATA_RING_BASE      0xd4300u
#define MWX7925_TX_MCU_RING_BASE       0xd43f0u
#define MWX7925_TX_FWDL_RING_BASE      0xd4400u
#define MWX7925_RX_FWDL_RING_BASE      0xd4500u
#define MWX7925_RX_DATA_RING_BASE      0xd4520u

/* WFDMA interrupt masks (OpenBSD if_mwxreg.h MT7925_INT_*). */
#define MWX7925_INT_RX_DONE_DATA       (1u << 2)
#define MWX7925_INT_RX_DONE_WM         (1u << 0)
#define MWX7925_INT_RX_DONE_ALL        (MWX7925_INT_RX_DONE_DATA | MWX7925_INT_RX_DONE_WM)
/* Linux mt7925_regs.h: MT7925_INT_TX_DONE_MCU_WM = ENA15 | ENA17
 * (bits 25 and 27), FWDL = ENA16 (bit 26), plus TX0..14 (GENMASK(18,4)).
 * OpenBSD's MT7925_INT_TX_DONE_ALL only sets ENA15 (0x0607fff0); follow
 * Linux (0x0e07fff0). */
#define MWX7925_HOST_TX_DONE_INT_ENA15 (1u << 25)
#define MWX7925_HOST_TX_DONE_INT_ENA16 (1u << 26)
#define MWX7925_HOST_TX_DONE_INT_ENA17 (1u << 27)
#define MWX7925_INT_TX_DONE_MCU_WM     (MWX7925_HOST_TX_DONE_INT_ENA15 | \
                                        MWX7925_HOST_TX_DONE_INT_ENA17)
#define MWX7925_INT_TX_DONE_FWDL       MWX7925_HOST_TX_DONE_INT_ENA16
#define MWX7925_INT_TX_DONE_MCU        (MWX7925_INT_TX_DONE_MCU_WM | \
                                        MWX7925_INT_TX_DONE_FWDL)
#define MWX7925_INT_TX_DONE_BAND0      (1u << 4)
#define MWX7925_INT_TX0_TO_TX14        0x0007fff0u  /* GENMASK(18,4) */
#define MWX7925_INT_TX_DONE_ALL        (MWX7925_INT_TX_DONE_MCU | \
                                        MWX7925_INT_TX_DONE_BAND0 | \
                                        MWX7925_INT_TX0_TO_TX14)
#define MWX7925_INT_MCU_CMD            (1u << 29)

/* True if reg falls in an L1 remap window (OpenBSD mwx_reg_addr). */
static inline bool mwx7925RegIsL1(uint32_t reg)
{
    return (reg >= 0x18000000u && reg < 0x18c00000u) ||
           (reg >= 0x70000000u && reg < 0x78000000u) ||
           (reg >= 0x7c000000u && reg < 0x7c400000u);
}

/* Value written to MT7925_HIF_REMAP_L1 before accessing an L1 window. */
static inline uint32_t mwx7925RegL1RemapValue(uint32_t reg)
{
    return (MWX7925_HIF_REG_BASE(reg) << MWX7925_HIF_REMAP_L1_SHIFT) &
           MWX7925_HIF_REMAP_L1_MASK;
}

/* BAR offset used to access reg after programming the L1 remap register. */
static inline uint32_t mwx7925RegL1Offset(uint32_t reg)
{
    return MWX7925_HIF_REMAP_BASE_L1 + MWX7925_HIF_REG_OFFSET(reg);
}

/* Direct fixed-map translation (OpenBSD mwx_reg_addr direct path). */
static inline bool mwx7925RegMapDirect(uint32_t reg, uint32_t *out)
{
    if (reg < MWX7925_REG_LOW_LIMIT) {
        if (out != nullptr) *out = reg;
        return true;
    }
    for (unsigned i = 0; i < sizeof(mwx7925FixedMap) / sizeof(mwx7925FixedMap[0]); i++) {
        if (reg < mwx7925FixedMap[i].phys)
            continue;
        uint32_t offset = reg - mwx7925FixedMap[i].phys;
        if (offset > mwx7925FixedMap[i].size)
            continue;
        if (out != nullptr) *out = mwx7925FixedMap[i].maps + offset;
        return true;
    }
    return false;
}

#endif /* Mwx7925Reg_h */
