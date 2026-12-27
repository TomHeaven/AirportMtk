/*
 * MwxFwNames.h — P9a-2 Connac2 firmware blob name selection.
 * Header-only and kernel-independent for host unit tests.
 */
#ifndef MwxFwNames_h
#define MwxFwNames_h

#include "MwxHwType.h"

#define MTK_FW_ROM_PATCH_NAME           "WIFI_MT7922_patch_mcu_1_1_hdr.bin"
#define MTK_FW_RAM_CODE_NAME            "WIFI_RAM_CODE_MT7922_1.bin"
#define MTK_FW_MT7921_ROM_PATCH_NAME    "WIFI_MT7961_patch_mcu_1_2_hdr.bin"
#define MTK_FW_MT7921_RAM_CODE_NAME     "WIFI_RAM_CODE_MT7961_1.bin"
#define MTK_FW_MT7920_ROM_PATCH_NAME    "WIFI_MT7961_patch_mcu_1a_2_hdr.bin"
#define MTK_FW_MT7920_RAM_CODE_NAME     "WIFI_RAM_CODE_MT7961_1a.bin"
#define MTK_FW_MT7902_ROM_PATCH_NAME    "WIFI_MT7902_patch_mcu_1_1_hdr.bin"
#define MTK_FW_MT7902_RAM_CODE_NAME     "WIFI_RAM_CODE_MT7902_1.bin"
/* P10: Connac3 (Linux linux-firmware mediatek/mt7925 basenames; embedded
 * since 2026-12-26 per user authorization of MT7925 firmware.  mtk_match()
 * binds 7925/0717 only when both blobs are present in FwBinary.cpp). */
#define MTK_FW_MT7925_ROM_PATCH_NAME    "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin"
#define MTK_FW_MT7925_RAM_CODE_NAME     "WIFI_RAM_CODE_MT7925_1_1.bin"

static inline const char *
mwxFwPatchName(enum MwxHwType t)
{
    switch (t) {
    case MWX_HW_MT7921: return MTK_FW_MT7921_ROM_PATCH_NAME;
    case MWX_HW_MT7920: return MTK_FW_MT7920_ROM_PATCH_NAME;
    case MWX_HW_MT7902: return MTK_FW_MT7902_ROM_PATCH_NAME;
    case MWX_HW_MT7925: return MTK_FW_MT7925_ROM_PATCH_NAME;
    case MWX_HW_MT7922:
    default:            return MTK_FW_ROM_PATCH_NAME;
    }
}

static inline const char *
mwxFwRamName(enum MwxHwType t)
{
    switch (t) {
    case MWX_HW_MT7921: return MTK_FW_MT7921_RAM_CODE_NAME;
    case MWX_HW_MT7920: return MTK_FW_MT7920_RAM_CODE_NAME;
    case MWX_HW_MT7902: return MTK_FW_MT7902_RAM_CODE_NAME;
    case MWX_HW_MT7925: return MTK_FW_MT7925_RAM_CODE_NAME;
    case MWX_HW_MT7922:
    default:            return MTK_FW_RAM_CODE_NAME;
    }
}

/* P9a: bind a PCI device ID only when its required firmware set is embedded.
 * MT7921 (0x7961/0x0608) may actually be MT7920 (MT_HW_BOUND bit7), so both
 * firmware sets must be present.  P10: 7925/0717 need the Connac3 firmware
 * set; until embedded (fw7925=false) they stay unbound. */
static inline bool
mwxPciDevidSupportedEx(uint16_t devid, bool fw7920, bool fw7921,
                       bool fw7922, bool fw7902, bool fw7925)
{
    switch (devid) {
    case 0x0616:
    case 0x7922:
        return fw7922;
    case 0x7961:
    case 0x0608:
        return fw7921 && fw7920;
    case 0x7920:
        return fw7920;
    case 0x7902:
        return fw7902;
    case 0x7925:
    case 0x0717:
        return fw7925;
    default:
        return false;
    }
}

/* Backward-compatible wrapper for existing Connac2 callers/tests. */
static inline bool
mwxPciDevidSupported(uint16_t devid, bool fw7920, bool fw7921,
                     bool fw7922, bool fw7902)
{
    return mwxPciDevidSupportedEx(devid, fw7920, fw7921, fw7922, fw7902,
                                  false);
}

#endif /* MwxFwNames_h */
