#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/MwxFwNames.h"
int main() {
    assert(!strcmp(mwxFwPatchName(MWX_HW_MT7922), "WIFI_MT7922_patch_mcu_1_1_hdr.bin"));
    assert(!strcmp(mwxFwRamName(MWX_HW_MT7922), "WIFI_RAM_CODE_MT7922_1.bin"));
    assert(!strcmp(mwxFwPatchName(MWX_HW_MT7921), "WIFI_MT7961_patch_mcu_1_2_hdr.bin"));
    assert(!strcmp(mwxFwRamName(MWX_HW_MT7921), "WIFI_RAM_CODE_MT7961_1.bin"));
    assert(!strcmp(mwxFwPatchName(MWX_HW_MT7920), "WIFI_MT7961_patch_mcu_1a_2_hdr.bin"));
    assert(!strcmp(mwxFwRamName(MWX_HW_MT7920), "WIFI_RAM_CODE_MT7961_1a.bin"));
    assert(!strcmp(mwxFwPatchName(MWX_HW_MT7902), "WIFI_MT7902_patch_mcu_1_1_hdr.bin"));
    assert(!strcmp(mwxFwRamName(MWX_HW_MT7902), "WIFI_RAM_CODE_MT7902_1.bin"));
    // PCI devid gating: MT7922 IDs need only MT7922 firmware; MT7921 pair
    // needs both MT7921 and MT7920 firmware; other IDs require their own.
    assert(mwxPciDevidSupported(0x0616, false, false, true, false));
    assert(mwxPciDevidSupported(0x7922, false, false, true, false));
    assert(!mwxPciDevidSupported(0x0616, true, true, false, true));
    assert(mwxPciDevidSupported(0x7961, true, true, false, false));
    assert(mwxPciDevidSupported(0x0608, true, true, false, false));
    assert(!mwxPciDevidSupported(0x7961, false, true, true, false));
    assert(!mwxPciDevidSupported(0x0608, true, false, true, false));
    assert(mwxPciDevidSupported(0x7920, true, false, false, false));
    assert(!mwxPciDevidSupported(0x7920, false, true, true, true));
    assert(mwxPciDevidSupported(0x7902, false, false, false, true));
    assert(!mwxPciDevidSupported(0x7902, true, true, true, false));
    assert(!mwxPciDevidSupported(0x1234, true, true, true, true));
    printf("MWX_FWNAMES_TEST_OK\n");
    return 0;
}
