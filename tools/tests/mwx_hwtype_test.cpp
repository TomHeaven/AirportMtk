#include <cassert>
#include <cstdio>
#include "kext/AirportMtk7922/hal_mwx/MwxHwType.h"
int main() {
    assert(mwxDetectHwType(0x7922, 0, 0x0616) == MWX_HW_MT7922);
    assert(mwxDetectHwType(0x7961, 0x80, 0x7961) == MWX_HW_MT7920);
    assert(mwxDetectHwType(0x7961, 0, 0x7961) == MWX_HW_MT7921);
    assert(mwxDetectHwType(0x7961, 0x7f, 0x7961) == MWX_HW_MT7921);
    assert(mwxDetectHwType(0x7920, 0, 0x7920) == MWX_HW_MT7920);
    assert(mwxDetectHwType(0x7902, 0, 0x7902) == MWX_HW_MT7902);
    assert(mwxDetectHwType(0x7925, 0, 0x7925) == MWX_HW_MT7925);
    assert(mwxDetectHwType(0x7925, 0, 0x0717) == MWX_HW_MT7925);
    assert(mwxDetectHwType(0x1234, 0, 0x7925) == MWX_HW_MT7925);
    assert(mwxDetectHwType(0x1234, 0, 0x0717) == MWX_HW_MT7925);
    assert(mwxDetectHwType(0x1234, 0, 0x7961) == MWX_HW_MT7921);
    assert(mwxDetectHwType(0x1234, 0, 0x0608) == MWX_HW_MT7921);
    assert(mwxDetectHwType(0x1234, 0, 0x7920) == MWX_HW_MT7920);
    assert(mwxDetectHwType(0x1234, 0, 0x7902) == MWX_HW_MT7902);
    assert(mwxDetectHwType(0x1234, 0, 0x0616) == MWX_HW_MT7922);
    printf("MWX_HWTYPE_TEST_OK\n");
    return 0;
}
