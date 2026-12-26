// Standalone syntax-check stub for compiling staged MtkAwdlInterface.cpp without the full controller.
// Not used by any build target.
#pragma once
#include <IOKit/IOService.h>
#include <Airport/AWDLCompat.h>
#include <Airport/IO80211Controller.h>
#include <HAL/MtkAwdlAnnouncement.hpp>
#include <HAL/Awdl/AWDLVisitPlan.hpp>

class AirportItlwm : public IO80211Controller {
    OSDeclareDefaultStructors(AirportItlwm)
public:
    IOReturn transmitAwdlAnnouncement(const uint8_t *, size_t, MtkAwdl::TxKind, uint8_t, bool doorbell = true);
    void flushAwdlData();
    IOReturn setAwdlMacAddress(const uint8_t *, bool);
    uint8_t getAwdlChannel(bool &allowed, uint8_t *visitHome = nullptr, uint8_t *windowChannel = nullptr);
    void serviceAwdlSlots(const uint8_t *, const MtkAwdl::VisitIntent * = nullptr);
    bool readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &);
    bool isMT7922();
};
