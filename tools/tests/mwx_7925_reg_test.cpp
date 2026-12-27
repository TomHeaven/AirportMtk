#include <cassert>
#include <cstdio>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Reg.h"

int main()
{
    // Fixed-map table size mirrors OpenBSD mt7925_fixed_map.
    assert(sizeof(mwx7925FixedMap) / sizeof(mwx7925FixedMap[0]) == 51);

    // Key constants pinned to OpenBSD if_mwxreg.h.
    assert(MWX7925_TX_MCU_RING_BASE == 0xd43f0);
    assert(MWX7925_HIF_REMAP_L1 == 0x155024);
    assert(MWX7925_HIF_REMAP_L1_MASK == 0xffff0000u);
    assert(MWX7925_HIF_REMAP_L1_SHIFT == 16);
    assert(MWX7925_HIF_REMAP_BASE_L1 == 0x130000);
    assert(MWX7925_WFSYS_SW_RST_B == 0x7c000140);
    assert(MWX7925_MDP_DCR0 == 0x820cc800);
    assert(MWX7925_MDP_DCR1 == 0x820cc804);
    assert(MWX7925_WTBL_UPDATE == 0x820d4380);
    assert(MWX7925_WTBL_UPDATE_WLAN_IDX_MASK == 0xfff);
    assert(MWX7925_WTBL_UPDATE_ADM_COUNT_CLEAR == (1u << 14));
    assert(MWX7925_MCU_RXD_BASE_SIZE == 32);
    assert(MWX7925_INT_RX_DONE_ALL == 0x5u);
    assert(MWX7925_INT_TX_DONE_MCU_WM == 0x0a000000u);
    assert(MWX7925_INT_TX_DONE_FWDL == 0x04000000u);
    assert(MWX7925_INT_TX_DONE_ALL == 0x0e07fff0u);
    assert(MWX7925_INT_MCU_CMD == (1u << 29));

    uint32_t out = 0;
    // Direct low-limit addresses pass through unchanged.
    assert(mwx7925RegMapDirect(0x0, &out) && out == 0x0);
    assert(mwx7925RegMapDirect(0x1f0000, &out) && out == 0x1f0000);
    // WFSYS reset WAR 0x7c000140 -> CONN_INFRA window 0xf0000 + 0x140.
    assert(mwx7925RegMapDirect(0x7c000140, &out) && out == 0xf0140u);
    // MDP DCR0 0x820cc800 -> PP window 0xe000 + 0x800.
    assert(mwx7925RegMapDirect(0x820cc800, &out) && out == 0x0e800u);
    // WTBL update 0x820d4380 -> WF_WTBLON window 0x30000 + 0x4380.
    assert(mwx7925RegMapDirect(0x820d4380, &out) && out == 0x34380u);
    // L1 window addresses are not direct-mapped.
    assert(!mwx7925RegMapDirect(0x18000140, &out));
    assert(!mwx7925RegMapDirect(0x70020000 - 0x1000, &out));
    // L1 remap value/offset for 0x18000140 (MT7921 WFSYS style address).
    assert(mwx7925RegIsL1(0x18000140));
    assert(mwx7925RegL1RemapValue(0x18000140) == 0x18000000u);
    assert(mwx7925RegL1RemapValue(0x7c000140) == 0x7c000000u);
    assert(mwx7925RegL1Offset(0x18000140) == 0x130140u);
    assert(!mwx7925RegIsL1(0x820cc800));
    // Unmapped hole returns false.
    assert(!mwx7925RegMapDirect(0x12345678, &out));

    printf("MWX_7925_REG_TEST_OK\n");
    return 0;
}
