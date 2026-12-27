/*
 * MwxHwType.h — P9a Connac2 chip-family detection helpers.
 * Header-only and free of kernel dependencies so it can be unit-tested on host.
 */
#ifndef MwxHwType_h
#define MwxHwType_h

#include <stdint.h>

/* P9a: Connac2 sibling chip families sharing the mt792x HAL layout.
 * P10: Connac3 (mt7925) is a separate HAL family (MT7927/MT7928 to follow
 * with their own firmware); only detection/reservation is added here. */
enum MwxHwType {
    MWX_HW_MT7920 = 0,
    MWX_HW_MT7921 = 1,
    MWX_HW_MT7922 = 2,
    MWX_HW_MT7902 = 3,
    MWX_HW_MT7925 = 4,
};

/* Detect chip family from MT_HW_CHIPID, MT_HW_BOUND and PCI device ID.
 * Mirrors Linux mt7921_pci / OpenBSD mwx: MT7921 (chipid 0x7961) with
 * MT_HW_BOUND bit7 is MT7920. Unknown chip IDs fall back to PCI devid,
 * then to MT7922. */
static inline enum MwxHwType
mwxDetectHwType(uint32_t chipId, uint32_t bound, uint16_t pciDevId)
{
    switch (chipId) {
    case 0x7922:
        return MWX_HW_MT7922;
    case 0x7961:
        return (bound & 0x80U) ? MWX_HW_MT7920 : MWX_HW_MT7921;
    case 0x7920:
        return MWX_HW_MT7920;
    case 0x7902:
        return MWX_HW_MT7902;
    case 0x7925:
        return MWX_HW_MT7925;
    default:
        if (pciDevId == 0x7961 || pciDevId == 0x0608)
            return MWX_HW_MT7921;
        if (pciDevId == 0x7920)
            return MWX_HW_MT7920;
        if (pciDevId == 0x7902)
            return MWX_HW_MT7902;
        if (pciDevId == 0x7925 || pciDevId == 0x0717)
            return MWX_HW_MT7925;
        return MWX_HW_MT7922;
    }
}

#endif /* MwxHwType_h */
