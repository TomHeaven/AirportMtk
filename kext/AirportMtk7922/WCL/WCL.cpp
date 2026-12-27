//
//  WCL.cpp
//  AirportMtk7922
//
//  Created by laobamac on 2026/10/1.
//  Copyright © 2026 laobamac. All rights reserved.
//

#ifdef AIRPORT_WCL
#include "../AirportMtk7922V2.hpp"
#include "../AirportMtk7922SkywalkInterface.hpp"
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <HAL/MtkBuildDiag.hpp>
#include <net80211/ieee80211_node.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_priv.h>

extern IOCommandGate *_fCommandGate;
extern "C" {
extern uint32_t gMtkLastDeauthReason, gMtkDeauthRxN, gMtkLastDeauthState;
extern uint32_t gMtkLastDeauthRawLen;
extern uint8_t gMtkLastDeauthRaw[40];
}

/* 2026-12-25 macOS 15 join diagnostics (MtkWclDbg IORegistry property). */
static uint32_t gWclScanReq, gWclScanErr, gWclJoinReq, gWclJoinDeferred, gWclSelfTest;
static uint32_t gWclAssocEvt, gWclAssocEvtOk, gWclAssocEvtFail;
static uint32_t gWclBeaconEvt, gWclBeaconWhileJoin, gWclBeaconAfterAssoc, gWclBeaconMatch, gWclBeaconNoBss;
static uint32_t gWclPublishBeacon, gWclPublishJoinMatch, gWclBssValidSet;
static uint32_t gWclFirstBeaconPost, gWclLinkStatusUpPost, gWclLinkStatusDownPost;
static uint32_t gWclFinishOk, gWclFinishFail, gWclConnectPost;
static uint32_t gWclDeauthEvt, gWclScanDoneEvt, gWclJoinTimeoutEvt, gWclReadyEvt, gWclStoppedEvt, gWclLinkUpCalls, gWclLinkDownCalls;
static uint32_t gWclPinOverride;
static uint32_t gWclJoinSelCount;
static uint8_t gWclJoinBssid[6], gWclLastBeaconBssid[6];
static uint32_t gWclLastBeaconLen, gWclLastBeaconValid;

struct AirportMtk7922SkywalkInterface::CountryUpdate {
    AirportMtk7922SkywalkInterface *interface;
    AirportMtk7922 *controller;
    IOCommandGate *gate;
    IO80211WorkQueue *queue;
    thread_call_t call;
};

void AirportMtk7922SkywalkInterface::deferWCLCountryUpdate()
{
    auto queue = instance->getWorkQueue();
    if (wclStopping || !_fCommandGate || !queue)
        return;
    auto update = static_cast<CountryUpdate *>(IOMalloc(sizeof(CountryUpdate)));
    if (!update)
        return;
    update->call = thread_call_allocate(wclCountryUpdateThread, update);
    if (!update->call) {
        IOFree(update, sizeof(*update));
        return;
    }
    update->interface = this;
    update->controller = instance;
    update->gate = _fCommandGate;
    update->queue = queue;
    retain();
    instance->retain();
    update->gate->retain();
    queue->retain();
    thread_call_enter(update->call);
}

void AirportMtk7922SkywalkInterface::wclCountryUpdateThread(void *arg, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    // Native country notifications synchronously query WCL. Holding the gate
    // is necessary, but executing on the driver's workloop thread is forbidden.
    update->gate->runAction(wclCountryUpdateGated, update);
    thread_call_free(update->call);
    update->interface->release();
    update->controller->release();
    update->gate->release();
    update->queue->release();
    IOFree(update, sizeof(*update));
}

IOReturn AirportMtk7922SkywalkInterface::wclCountryUpdateGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    if (update->interface->wclStopping)
        return kIOReturnNotReady;
    if (!update->queue->inGate() || update->queue->onThread())
        return kIOReturnNotPermitted;
    update->interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, nullptr, 0, false);
    return kIOReturnSuccess;
}

bool AirportMtk7922SkywalkInterface::initWCL()
{
    joinTimer = IOTimerEventSource::timerEventSource(this, wclJoinTimeout);
    if (!joinTimer)
        return false;
    return instance->getWorkQueue()->addEventSource(joinTimer) == kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::stopWCL()
{
    // Pending country tasks must observe shutdown under the same gate.
    if (_fCommandGate)
        _fCommandGate->runAction(stopWCLGated, this);
    wclStopping = true;
    if (joinTimer) {
        joinTimer->cancelTimeout();
        if (joinTimer->getWorkLoop())
            joinTimer->getWorkLoop()->removeEventSource(joinTimer);
        OSSafeReleaseNULL(joinTimer);
    }
    if (scanSource)
        scanSource->cancelTimeout();
    scanPending = joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    if (fHalService) {
        ieee80211com *ic = fHalService->get80211Controller();
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_scan_requested = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    }
}

IOReturn AirportMtk7922SkywalkInterface::stopWCLGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto self = static_cast<AirportMtk7922SkywalkInterface *>(arg);
    self->portAuthorized = false;
    self->updateWCLLinkQuality(true);
    self->wclStopping = true;
    return kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::updateWCLLinkQuality(bool force)
{
    if (_fCommandGate)
        _fCommandGate->runAction(updateWCLLinkQualityGated, this,
                                reinterpret_cast<void *>(uintptr_t(force)));
}

IOReturn AirportMtk7922SkywalkInterface::updateWCLLinkQualityGated(
    OSObject *, void *arg0, void *arg1, void *, void *)
{
    auto self = static_cast<AirportMtk7922SkywalkInterface *>(arg0);
    if (self->wclStopping || !self->fHalService)
        return kIOReturnNotReady;
    auto queue = self->instance->getWorkQueue();
    if (!queue || !queue->inGate())
        return kIOReturnNotPermitted;
    auto interface = self->mExpansionData ? self->getBSDInterface() : nullptr;
    if (!interface) {
        self->wclLinkQualityInterface = nullptr;
        self->wclReportedLinkQuality = -2;
        return kIOReturnNotReady;
    }
    auto ic = self->fHalService->get80211Controller();
    int quality = -2;
    if (self->portAuthorized && self->linkState() == kIO80211NetworkLinkUp &&
        (ifnet_flags(interface) & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING) &&
        ic && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss &&
        IEEE80211_ADDR_EQ(ic->ic_bss->ni_bssid, self->joinBSSID)) {
        int rssi = MTK_MIN_DBM + ic->ic_bss->ni_rssi;
        quality = rssi >= -70 ? 100 : (rssi >= -85 ? 50 : 20);
    }
    if (arg1 || quality != self->wclReportedLinkQuality ||
        interface != self->wclLinkQualityInterface) {
        self->setLQM(static_cast<unsigned long long>(static_cast<long long>(quality)));
        self->wclReportedLinkQuality = quality;
        self->wclLinkQualityInterface = interface;
    }
    return kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::debugSelfTestJoin()
{
    ieee80211com *ic = fHalService ? fHalService->get80211Controller() : nullptr;
    if (!ic || ic->ic_state != IEEE80211_S_SCAN || joinPending)
        return;
    struct ieee80211_node *ni, *best = nullptr;
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (ni->ni_esslen != 4 || memcmp(ni->ni_essid, "Home", 4) != 0)
            continue;
        if (!best || (int)ni->ni_rssi > (int)best->ni_rssi)
            best = ni;
    }
    if (!best) {
        RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
            if (ni->ni_esslen > 0 && (ni->ni_rsnprotos & IEEE80211_PROTO_RSN) &&
                (!best || (int)ni->ni_rssi > (int)best->ni_rssi))
                best = ni;
        }
    }
    if (!best) {
        publishWCLDebug("selftest-no-bss");
        return;
    }
    AirportWCL::JoinRequest join = {};
    join.lowerAuth = 1;
    join.upperAuth = APPLE80211_AUTHTYPE_WPA2_PSK;
    join.ssidLength = best->ni_esslen;
    memcpy(join.ssid, best->ni_essid, best->ni_esslen > 32 ? 32 : best->ni_esslen);
    join.keyLength = 32;
    join.keyCipher = 6;
    join.keyIndex = 0;
    memset(join.key, 0x33, sizeof(join.key));
    static const uint8_t rsn[] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
        0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
        0x00, 0x00 };
    join.rsnLength = sizeof(rsn);
    memcpy(join.rsn, rsn, sizeof(rsn));
    memcpy(join.bssid, best->ni_bssid, 6);
    gWclSelfTest++;
    publishWCLDebug("selftest-join-begin");
    IOReturn rv = startWCLJoin(join);
    publishWCLDebug(rv == kIOReturnSuccess ? "selftest-join-ok" : "selftest-join-err");
}

void AirportMtk7922SkywalkInterface::publishWCLDebug(const char *tag)
{
    char b[480];
    int l = 0;
    l += snprintf(b + l, sizeof(b) - (size_t)l,
        "tag=%s scanReq=%u scanErr=%u joinReq=%u defer=%u self=%u pin=%u sel=%u assoc=%u/%u/%u "
        "beacon=%u bj=%u ba=%u bm=%u nobss=%u pub=%u pjm=%u validSet=%u "
        "fb=%u lsu=%u lsd=%u fin=%u/%u conn=%u deauth=%u scandone=%u jto=%u "
        "ready=%u/%u link=%u/%u",
        tag ? tag : "-", (unsigned)gWclScanReq, (unsigned)gWclScanErr,
        (unsigned)gWclJoinReq, (unsigned)gWclJoinDeferred, (unsigned)gWclSelfTest,
        (unsigned)gWclPinOverride, (unsigned)gWclJoinSelCount,
        (unsigned)gWclAssocEvt, (unsigned)gWclAssocEvtOk, (unsigned)gWclAssocEvtFail,
        (unsigned)gWclBeaconEvt, (unsigned)gWclBeaconWhileJoin,
        (unsigned)gWclBeaconAfterAssoc, (unsigned)gWclBeaconMatch,
        (unsigned)gWclBeaconNoBss, (unsigned)gWclPublishBeacon,
        (unsigned)gWclPublishJoinMatch, (unsigned)gWclBssValidSet,
        (unsigned)gWclFirstBeaconPost, (unsigned)gWclLinkStatusUpPost,
        (unsigned)gWclLinkStatusDownPost, (unsigned)gWclFinishOk,
        (unsigned)gWclFinishFail, (unsigned)gWclConnectPost,
        (unsigned)gWclDeauthEvt, (unsigned)gWclScanDoneEvt,
        (unsigned)gWclJoinTimeoutEvt, (unsigned)gWclReadyEvt,
        (unsigned)gWclStoppedEvt, (unsigned)gWclLinkUpCalls,
        (unsigned)gWclLinkDownCalls);
    l += snprintf(b + l, sizeof(b) - (size_t)l,
        " flags[jp=%d an=%d fb=%d pa=%d bv=%d stop=%d st=%d] jb=%02x:%02x:%02x:%02x:%02x:%02x lb=%02x:%02x:%02x:%02x:%02x:%02x blen=%u bvalid=%u",
        joinPending ? 1 : 0, assocNotified ? 1 : 0, firstBeaconNotified ? 1 : 0,
        portAuthorized ? 1 : 0, wclBssValid ? 1 : 0, wclStopping ? 1 : 0,
        fHalService ? (int)fHalService->get80211Controller()->ic_state : -1,
        gWclJoinBssid[0], gWclJoinBssid[1], gWclJoinBssid[2],
        gWclJoinBssid[3], gWclJoinBssid[4], gWclJoinBssid[5],
        gWclLastBeaconBssid[0], gWclLastBeaconBssid[1], gWclLastBeaconBssid[2],
        gWclLastBeaconBssid[3], gWclLastBeaconBssid[4], gWclLastBeaconBssid[5],
        (unsigned)gWclLastBeaconLen, (unsigned)gWclLastBeaconValid);
    if (instance) {
        OSString *str = OSString::withCString(b);
        if (str) { mtkDiagSetProp(instance, "MtkWclDbg", str); str->release(); }
    }
}

void AirportMtk7922SkywalkInterface::free()
{
    if (joinTimer)
        stopWCL();
    IO80211InfraProtocol::free();
}

IOReturn AirportMtk7922SkywalkInterface::wclCommand(OSObject *, void *a0, void *a1, void *a2, void *)
{
    auto self = static_cast<AirportMtk7922SkywalkInterface *>(a0);
    if (self->wclStopping)
        return kIOReturnNotReady;
    switch (uintptr_t(a1)) {
        case 13: return self->copyWCLChannels(a2);
        case 14: return self->copyWCLTrafficCounters(a2);
        case 15:
            return self->fHalService->setScanHomeAwayTime(
                AirportWCL::read32(static_cast<const uint8_t *>(a2)));
        case 12:
            self->handleWCLEvent(int(uintptr_t(a2)), nullptr);
            return kIOReturnSuccess;
        case 11: self->clearWCLPMKSA(); return kIOReturnSuccess;
        case 8: return self->installWCLKey(static_cast<apple80211_key *>(a2));
        case 9: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), true);
        case 10: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), false);
        case 0: return self->beginWCLScan(static_cast<apple80211ScanRequest *>(a2));
        case 1: return self->beginWCLJoin(static_cast<apple80211AssocCandidates *>(a2));
        case 2: return self->abortWCLJoin();
        case 3: return self->leaveWCLNetwork();
        case 6: return self->copyWCLExtendedBss(a2);
        case 7:
            if (!a2 || !self->wclBssValid || !self->wclAssociatedBeacons)
                return kIOReturnNotReady;
            memcpy(a2, self->wclBeaconInfo, sizeof(self->wclBeaconInfo));
            return kIOReturnSuccess;
        case 5:
            if (!a2 || !self->wclBssValid)
                return kIOReturnNotReady;
            memcpy(a2, self->wclBssInfo, sizeof(self->wclBssInfo));
            return kIOReturnSuccess;
        case 4:
            self->finishWCLScan(kIOReturnAborted);
            return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_SCAN_REQ(apple80211ScanRequest *request)
{
    gWclScanReq++;
    IOReturn rv = _fCommandGate->runAction(wclCommand, this, nullptr, request);
    if (rv != kIOReturnSuccess) gWclScanErr++;
    return rv;
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_SCAN_ABORT(void *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(4));
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_ASSOCIATE(apple80211AssocCandidates *request)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(1), request);
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportMtk7922SkywalkInterface::setWCL_JOIN_ABORT(void *)
#else
IOReturn AirportMtk7922SkywalkInterface::setWCL_JOIN_ABORT(apple80211_wcl_abort_join *)
#endif
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(2));
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_LEAVE_NETWORK(apple80211_leave_network *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(3));
}

IOReturn AirportMtk7922SkywalkInterface::beginWCLScan(apple80211ScanRequest *request)
{
    AirportWCL::ScanRequest scan;
    if (!AirportWCL::decodeScan(request, 0x1550, scan))
        return kIOReturnBadArgument;
    ieee80211com *ic = fHalService->get80211Controller();
    if (!(ic->ic_if.if_flags & IFF_RUNNING))
        return kIOReturnNotReady;
    if (scanPending || joinPending || (ic->ic_flags & IEEE80211_F_BGSCAN))
        return kIOReturnBusy;
    if (ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC)
        return kIOReturnBusy;
    if (scan.channelCount) {
        bool usable = false;
        for (unsigned channel = 1; channel <= IEEE80211_CHAN_MAX; ++channel)
            if (ic->ic_channels[channel].ic_flags &&
                AirportWCL::scanChannelSelected(scan.channels, true, channel))
                usable = true;
        if (!usable)
            return kIOReturnUnsupported;
    }
    scanPending = true;
    scanCompleted = false;
    scanSkipCompletion = ic->ic_state == IEEE80211_S_SCAN &&
        ((scan.type != 2 && scan.ssidLength != 0) ||
         ic->ic_wcl_scan_ssid_length != 0 || ic->ic_des_esslen != 0);
    ic->ic_wcl_scan_requested = true;
    ic->ic_wcl_scan_active = scan.type != 2;
    ic->ic_wcl_scan_ssid_length = scan.type == 2 ? 0 : scan.ssidLength;
    memcpy(ic->ic_wcl_scan_ssid, scan.ssid, sizeof(scan.ssid));
    ic->ic_wcl_scan_restricted = scan.channelCount != 0;
    memcpy(ic->ic_wcl_scan_channels, scan.channels, sizeof(scan.channels));
    scanSource->setTimeoutMS(20000);
    if (ic->ic_state == IEEE80211_S_RUN) {
        ieee80211_begin_cache_bgscan(&ic->ic_if);
        if (!(ic->ic_flags & IEEE80211_F_BGSCAN)) {
            scanPending = false;
            ic->ic_wcl_scan_requested = false;
            scanSource->cancelTimeout();
            return kIOReturnBusy;
        }
    } else if (ic->ic_state != IEEE80211_S_SCAN) {
        int error = ic->ic_newstate(ic, IEEE80211_S_SCAN, -1);
        if (error) {
            scanPending = false;
            ic->ic_wcl_scan_requested = false;
            scanSource->cancelTimeout();
            return kIOReturnError;
        }
    } else {
        /* Already in S_SCAN (e.g. after leaveWCLNetwork): explicitly kick a
         * fresh hardware scan for this request.  end_scan's single-pass
         * return leaves the state in SCAN without an active scan; without
         * this the request would time out after 20s (pre-association scan
         * after AP DEAUTH). */
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL)
            mx->requestWclScanStart();
    }
    return kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::finishWCLScan(IOReturn status)
{
    if (!scanPending)
        return;
    scanPending = false;
    scanCompleted = false;
    scanSource->cancelTimeout();
    fHalService->get80211Controller()->ic_wcl_scan_requested = false;
    instance->postMessage(this, AirportWCL::ScanDone, &status, sizeof(status), true);
}

void AirportMtk7922SkywalkInterface::completeWCLScan()
{
    if (!wclStopping)
        finishWCLScan(scanCompleted ? kIOReturnSuccess : kIOReturnTimeout);
}

void AirportMtk7922SkywalkInterface::publishWCLBeacon(const ieee80211_node *node, const uint8_t *ies, size_t length)
{
    if (!node || node->ni_esslen > 32 || !AirportWCL::validIEs(ies, length))
        return;
    ieee80211com *ic = fHalService->get80211Controller();
    if (!node->ni_chan || node->ni_chan == IEEE80211_CHAN_ANYC)
        return;
    unsigned channel = ieee80211_chan2ieee(ic, node->ni_chan);
    if (!channel || channel > 196)
        return;
    size_t size = sizeof(AirportWCL::BeaconMetadata) + length;
    auto metadata = static_cast<AirportWCL::BeaconMetadata *>(IOMalloc(size));
    if (!metadata)
        return;
    *metadata = {};
    metadata->ieLength = uint32_t(length);
    metadata->channelSpec = uint16_t(channel | (IEEE80211_IS_CHAN_5GHZ(node->ni_chan) ? 0xd000 : 0x1000));
    metadata->channel = channel;
    metadata->ssidLength = node->ni_esslen;
    memcpy(metadata->ssid, node->ni_essid, node->ni_esslen);
    memcpy(metadata->bssid, node->ni_bssid, 6);
    metadata->rssi = MTK_MIN_DBM + node->ni_rssi;
    metadata->interval = node->ni_intval;
    metadata->capability = node->ni_capinfo;
    metadata->flags = AirportWCL::SSIDPresent | AirportWCL::RSSIValid;
    memcpy(metadata + 1, ies, length);
    metadata->ieLength = uint32_t(AirportWCL::selectWPA2TransitionMode(
        reinterpret_cast<uint8_t *>(metadata + 1), length));
    size_t messageSize = sizeof(*metadata) + metadata->ieLength;
    gWclPublishBeacon++;
    if (assocNotified && IEEE80211_ADDR_EQ(node->ni_bssid, joinBSSID)) {
        gWclPublishJoinMatch++;
        wclBssValid = messageSize <= sizeof(wclBssInfo);
        if (wclBssValid) {
            gWclBssValidSet++;
            bzero(wclBssInfo, sizeof(wclBssInfo));
            memcpy(wclBssInfo, metadata, messageSize);
        }
    }
    instance->postMessage(this, AirportWCL::ScanResult, metadata, messageSize, true);
    IOFree(metadata, size);
}

void AirportMtk7922SkywalkInterface::clearWCLPMKSA()
{
    auto ic = fHalService->get80211Controller();
    ieee80211_pmk *pmk;
    while ((pmk = TAILQ_FIRST(&ic->ic_pmksa))) {
        TAILQ_REMOVE(&ic->ic_pmksa, pmk, pmk_next);
        explicit_bzero(pmk, sizeof(*pmk));
        ::free(pmk);
    }
}

IOReturn AirportMtk7922SkywalkInterface::setCLEAR_PMKSA_CACHE(void *)
{
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(11));
}

IOReturn AirportMtk7922SkywalkInterface::installWCLKey(apple80211_key *key)
{
    static_assert(sizeof(apple80211_key) == 0x94, "WCL cipher key layout");
    if (!key || !AirportWCL::validCipherKey(key->key_cipher_type, key->key_len,
            key->key_flags, key->key_index, key->key_rsc_len))
        return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    auto ni = ic->ic_bss;
    if (!ic->ic_wcl_enterprise || !ni || ic->ic_state != IEEE80211_S_RUN)
        return kIOReturnNotReady;
    if (key->key_cipher_type == APPLE80211_CIPHER_PMK ||
        key->key_cipher_type == APPLE80211_CIPHER_PMKSA ||
        key->key_cipher_type == APPLE80211_CIPHER_MSK) {
        // WCL's native user-client rejects PTK/GTK, and delivers a PMK/MSK
        // instead. Use the existing net80211 four-way/group-key handshake.
        if (!ieee80211_is_8021x_akm((enum ieee80211_akm)ni->ni_rsnakms))
            return kIOReturnBadArgument;
        uint8_t any = 0;
        for (auto byte : key->key_ea.octet) any |= byte;
        if (any && !IEEE80211_ADDR_EQ(key->key_ea.octet, ni->ni_bssid))
            return kIOReturnBadArgument;
        auto pmk = ieee80211_pmksa_add(ic, (enum ieee80211_akm)ni->ni_rsnakms,
                                     ni->ni_macaddr, key->key, 0);
        IOReturn result = pmk ? kIOReturnSuccess : kIOReturnNoMemory;
        return result;
    }
    return kIOReturnUnsupported;
}

IOReturn AirportMtk7922SkywalkInterface::accessWCLRSN(apple80211_rsn_ie_data *data, bool write)
{
    if (!data) return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    if (write) {
        if (!AirportWCL::validRSNOverride(data->ie, data->len))
            return kIOReturnBadArgument;
        // net80211 constructs negotiated IEs for its own key handshake.
        return kIOReturnUnsupported;

    }
    const uint8_t *ie = ic->ic_bss ? ic->ic_bss->ni_rsnie : nullptr;
    if (!ie) return kIOReturnNotReady;
    size_t length = size_t(ie[1]) + 2;
    if (length > sizeof(data->ie)) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->len = length;
    memcpy(data->ie, ie, length);
    return kIOReturnSuccess;
}

/* Automatic BSS selection for airportd/WCL joins.
 *
 * airportd hands us a single BSSID chosen mostly by RSSI.  On a multi-node
 * mesh this can pick a nearby leaf whose wireless backhaul caps throughput at
 * ~30MB/s even though a main/root BSS of the same ESS delivers 45-55MB/s.
 * Re-rank same-SSID nodes from our net80211 scan tree: stay on the requested
 * band/security class, give a large tie-break bonus to VHT160-class radios
 * (SGI160 / 160MHz capability, typical of the wired/root node in this mesh),
 * and otherwise prefer RSSI, VHT80 and UNII-3 ch>=149. */
static int
wclJoinNodeScore(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    if (ic == NULL || ni == NULL || ni->ni_chan == NULL ||
        ni->ni_chan == IEEE80211_CHAN_ANYC)
        return -100000;
    bool is5 = IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) != 0;
    int score = (int)ni->ni_rssi;       /* 0..~95 = RSSI dBm + 100 */
    score += is5 ? 10 : -20;
    if (ieee80211_node_supports_vht(ni)) {
        score += 6;
        if (ni->ni_vhtcaps & IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK)
            score += 15;
        if (ni->ni_vhtcaps & IEEE80211_VHTCAP_SHORT_GI_160)
            score += 25;
        if (ni->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_80MHZ ||
            ni->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_80P80MHZ)
            score += 4;
    } else if (ieee80211_node_supports_ht(ni)) {
        score += 2;
    }
    unsigned ch = ieee80211_chan2ieee(ic, ni->ni_chan);
    if (is5 && ch >= 149)
        score += 5;
    if (ni->ni_fails)
        score -= (int)ni->ni_fails * 3;
    if (ni->ni_assoc_fail)
        score -= 2;
    return score;
}

static bool
wclSelectBetterBss(struct ieee80211com *ic, const AirportWCL::JoinRequest &join,
                   uint8_t selected[6], char *info, size_t infoCap,
                   uint8_t *selChan = NULL, uint8_t *selBand = NULL,
                   uint8_t onlyChan = 0)
{
    struct ieee80211_node *req = NULL, *best = NULL, *ni;
    if (ic == NULL || selected == NULL)
        return false;
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (IEEE80211_ADDR_EQ(ni->ni_bssid, join.bssid)) {
            req = ni;
            break;
        }
    }
    if (req == NULL || req->ni_chan == NULL ||
        req->ni_chan == IEEE80211_CHAN_ANYC)
        return false;
    bool req5 = IEEE80211_IS_CHAN_5GHZ(req->ni_chan) != 0;
    int reqScore = wclJoinNodeScore(ic, req);
    int bestScore = -100000;
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (ni->ni_esslen != join.ssidLength ||
            (join.ssidLength &&
             memcmp(ni->ni_essid, join.ssid, join.ssidLength) != 0))
            continue;
        if (ni->ni_chan == NULL || ni->ni_chan == IEEE80211_CHAN_ANYC)
            continue;
        if (onlyChan != 0 &&
            ieee80211_chan2ieee(ic, ni->ni_chan) != onlyChan)
            continue;
        if ((IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) != 0) != req5)
            continue;
        if ((ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY) !=
            (req->ni_capinfo & IEEE80211_CAPINFO_PRIVACY))
            continue;
        if ((ni->ni_rsnprotos & (IEEE80211_PROTO_RSN | IEEE80211_PROTO_WPA)) !=
            (req->ni_rsnprotos & (IEEE80211_PROTO_RSN | IEEE80211_PROTO_WPA)))
            continue;
        int sc = wclJoinNodeScore(ic, ni);
        if (best == NULL || sc > bestScore) {
            best = ni;
            bestScore = sc;
        }
    }
    if (best == NULL || IEEE80211_ADDR_EQ(best->ni_bssid, join.bssid))
        return false;
    if (bestScore < reqScore + 6)
        return false;
    memcpy(selected, best->ni_bssid, 6);
    if (selChan != NULL)
        *selChan = (uint8_t)ieee80211_chan2ieee(ic, best->ni_chan);
    if (selBand != NULL)
        *selBand = IEEE80211_IS_CHAN_2GHZ(best->ni_chan) ? 1 : 2;
    if (info != NULL && infoCap > 0) {
        snprintf(info, infoCap,
                 "req=%02x:%02x:%02x:%02x:%02x:%02x s=%d rssi=%u -> "
                 "sel=%02x:%02x:%02x:%02x:%02x:%02x s=%d rssi=%u",
                 join.bssid[0], join.bssid[1], join.bssid[2],
                 join.bssid[3], join.bssid[4], join.bssid[5],
                 reqScore, (unsigned)req->ni_rssi,
                 selected[0], selected[1], selected[2],
                 selected[3], selected[4], selected[5],
                 bestScore, (unsigned)best->ni_rssi);
    }
    return true;
}

IOReturn AirportMtk7922SkywalkInterface::beginWCLJoin(apple80211AssocCandidates *request)
{
    AirportWCL::JoinRequest join;
    gWclJoinReq++;
    if (!AirportWCL::decodeJoin(request, 0x2cc, join)) {
        publishWCLDebug("join-badarg");
        return kIOReturnBadArgument;
    }
    IOReturn rv = startWCLJoin(join);
    publishWCLDebug(rv == kIOReturnSuccess ? "join-start-ok" : "join-start-err");
    return rv;
}

IOReturn AirportMtk7922SkywalkInterface::startWCLJoin(AirportWCL::JoinRequest &join)
{
    uint8_t reqBss[6];
    memcpy(reqBss, join.bssid, 6);
    auto auth = AirportWCL::classifyLegacyAuth(join);
    bool personal = auth == AirportWCL::LegacyAuth::Personal;
    bool enterprise = auth == AirportWCL::LegacyAuth::Enterprise;
    bool supported = auth != AirportWCL::LegacyAuth::Invalid;
    ieee80211com *ic = fHalService->get80211Controller();
    bool wclReselected = false;
    uint8_t wclSelChan = 0, wclSelBand = 0;
    {
        /* Diagnostic MTBP pin: apply it to airportd/WCL join requests too,
         * so net80211, WCL joinBSSID and the 4-way handshake all agree on
         * the pinned BSS. */
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        uint8_t pin[6] = {};
        if (mx != NULL)
            mx->getBssidPin(pin);
        if ((pin[0] | pin[1] | pin[2] | pin[3] | pin[4] | pin[5]) != 0 &&
            memcmp(pin, join.bssid, 6) != 0) {
            memcpy(join.bssid, pin, 6);
            gWclPinOverride++;
        } else if ((pin[0] | pin[1] | pin[2] | pin[3] | pin[4] | pin[5]) == 0) {
            if (!wclStartupJoinSettled || wclReselectDisabled) {
                if (mx != NULL)
                    mx->noteEvent("WCLresel skip=%s b=%02x%02x%02x%02x%02x%02x",
                                  !wclStartupJoinSettled ? "first" : "fail",
                                  join.bssid[0], join.bssid[1], join.bssid[2],
                                  join.bssid[3], join.bssid[4], join.bssid[5]);
            } else {
                uint8_t sel[6];
                char info[192] = {};
                if (wclSelectBetterBss(ic, join, sel, info, sizeof(info),
                                       &wclSelChan, &wclSelBand) &&
                    memcmp(sel, join.bssid, 6) != 0) {
                    memcpy(join.bssid, sel, 6);
                    wclReselected = true;
                    gWclJoinSelCount++;
                    if (instance != NULL) {
                        OSString *str = OSString::withCString(info);
                        if (str) {
                            mtkDiagSetProp(instance, "MtkWclJoinSel", str);
                            str->release();
                        }
                    }
                }
            }
        }
    }
    memcpy(gWclJoinBssid, join.bssid, 6);
    {
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL)
            mx->noteEvent("WCLjoin req=%02x%02x%02x%02x%02x%02x sel=%02x%02x%02x%02x%02x%02x",
                          reqBss[0], reqBss[1], reqBss[2], reqBss[3], reqBss[4], reqBss[5],
                          join.bssid[0], join.bssid[1], join.bssid[2],
                          join.bssid[3], join.bssid[4], join.bssid[5]);
    }
    // Applying a private MAC restarts firmware asynchronously. WCL can issue
    // the association before that restart has completed; keep one request
    // until the HAL reports READY rather than making the user retry it.
    if (supported && !joinPending && ic->ic_wcl_mac_reconfig &&
        (ic->ic_if.if_flags & IFF_UP)) {
        deferredJoin = join;
        memcpy(joinBSSID, join.bssid, sizeof(joinBSSID));
        explicit_bzero(&join, sizeof(join));
        joinDeferred = joinPending = true;
        joinTimer->setTimeoutMS(30000);
        gWclJoinDeferred++;
        publishWCLDebug("join-deferred");
        return kIOReturnSuccess;
    }
    if (!supported || !(ic->ic_if.if_flags & IFF_RUNNING) || joinPending || scanPending) {
        explicit_bzero(&join, sizeof(join));
        return !supported ? kIOReturnUnsupported : kIOReturnBusy;
    }
    if (ic->ic_state == IEEE80211_S_RUN || ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC)
        leaveWCLNetwork();
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    clearWCLPMKSA();
    ic->ic_flags &= ~(IEEE80211_F_AUTO_JOIN | IEEE80211_F_PSK);
    ic->ic_wcl_enterprise = enterprise;

    if (personal || enterprise) {
        ieee80211_wpaparams wpa = {};
        wpa.i_enabled = 1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA_PSK))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA2 | APPLE80211_AUTHTYPE_WPA2_PSK |
                              APPLE80211_AUTHTYPE_SHA256_PSK | APPLE80211_AUTHTYPE_SHA256_8021X))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA2;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA_PSK | APPLE80211_AUTHTYPE_WPA2_PSK))
            wpa.i_akms |= IEEE80211_WPA_AKM_PSK;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2))
            wpa.i_akms |= IEEE80211_WPA_AKM_8021X;
        if (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_PSK) {
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_PSK;
            wpa.i_akms |= IEEE80211_WPA_AKM_PSK;
        }
        if (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_8021X)
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_8021X;
        wpa.i_ciphers = IEEE80211_WPA_CIPHER_CCMP | IEEE80211_WPA_CIPHER_TKIP;
        if (join.rsnLength >= 8 && join.rsn[0] == IEEE80211_ELEMID_RSN &&
            join.rsn[4] == 0 && join.rsn[5] == 0x0f && join.rsn[6] == 0xac) {
            if (join.rsn[7] == 2) wpa.i_groupcipher = IEEE80211_WPA_CIPHER_TKIP;
            if (join.rsn[7] == 4) wpa.i_groupcipher = IEEE80211_WPA_CIPHER_CCMP;
        }
        int error = ieee80211_ioctl_setwpaparms(ic, &wpa);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
        if (personal) {
            memcpy(ic->ic_psk, join.key, sizeof(ic->ic_psk));
            ic->ic_flags |= IEEE80211_F_PSK;
        } else if (join.keyLength == IEEE80211_PMK_LEN) {
            bool cached = true;
            if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_8021X, join.bssid, join.key, 0) != nullptr;
            if (cached && (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_8021X))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_SHA256_8021X, join.bssid, join.key, 0) != nullptr;
            if (!cached) {
                clearWCLPMKSA();
                explicit_bzero(&join, sizeof(join));
                return kIOReturnNoMemory;
            }
        }
    } else if (auth == AirportWCL::LegacyAuth::Wep) {
        ieee80211_nwkey keys = {};
        keys.i_wepon = IEEE80211_NWKEY_WEP;
        keys.i_defkid = join.keyIndex + 1;
        keys.i_key[join.keyIndex].i_keylen = join.keyLength;
        keys.i_key[join.keyIndex].i_keydat = join.key;
        int error = ieee80211_ioctl_setnwkeys(ic, &keys);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
    }
    ic->ic_des_esslen = join.ssidLength;
    memcpy(ic->ic_des_essid, join.ssid, sizeof(ic->ic_des_essid));
    memcpy(ic->ic_des_bssid, join.bssid, 6);
    memcpy(joinBSSID, join.bssid, 6);
    ic->ic_flags |= IEEE80211_F_DESBSSID;
    ic->ic_wcl_join_requested = true;
    ic->ic_wcl_scan_requested = false;
    current_authtype_lower = join.lowerAuth;
    current_authtype_upper = join.upperAuth;
    explicit_bzero(&join, sizeof(join));
    wclBssValid = false;
    joinPending = true;
    wclLastAssocTick = 0;
    assocNotified = firstBeaconNotified = portAuthorized = false;
    wclAssociatedBeacons = 0;
    bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
    disassocIsVoluntary = false;
    joinTimer->setTimeoutMS(30000);
    {
        /* Power-toggle reconnect: the AP deauths 3s after the first assoc
         * and airportd immediately re-joins the same BSSID.  If we were
         * just running on that BSS, scan only its known channel instead of
         * spending ~6s scanning all channels; net80211 falls back to a full
         * scan if the target is not found. */
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL) {
            if (wclReselected && wclSelChan != 0) {
                (void)mx->armJoinFastScanChannel(joinBSSID, wclSelChan,
                                                 wclSelBand);
            } else if (!mx->armJoinFastScan(joinBSSID)) {
                /* Cold boot / first join: the requested BSS is in the scan
                 * tree from airportd's initial scan, but no prior RUN exists
                 * to derive its channel from.  Fast-scan just the requested
                 * BSS's channel (neighbors of the same ESS on that channel,
                 * e.g. .54 on ch149, are discovered in the same dwell) so the
                 * join scan takes ~0.3s instead of a ~2.8s full scan. */
                uint8_t rc = 0, rb = 0;
                struct ieee80211_node *rni;
                /* airportd's join candidate usually carries the BSS channel
                 * spec (same channel | 0xd000/0x1000 encoding we publish in
                 * beacon metadata); this survives the net80211 INIT/tree
                 * clear at boot MAC reconfig where the scan tree is empty. */
                uint16_t cs = join.channelSpec;
                uint8_t csCh = (uint8_t)(cs & 0x0fff);
                if (csCh >= 1 && csCh <= 196) {
                    rc = csCh;
                    rb = (((cs & 0xf000) == 0xd000) || csCh > 14) ? 2 : 1;
                }
                if (rc == 0 &&
                    !mx->lookupKnownBssChan(joinBSSID, &rc, &rb)) {
                    RB_FOREACH(rni, ieee80211_tree, &ic->ic_tree) {
                        if (IEEE80211_ADDR_EQ(rni->ni_bssid, joinBSSID) &&
                            rni->ni_chan != NULL &&
                            rni->ni_chan != IEEE80211_CHAN_ANYC) {
                            rc = (uint8_t)ieee80211_chan2ieee(ic, rni->ni_chan);
                            rb = IEEE80211_IS_CHAN_2GHZ(rni->ni_chan) ? 1 : 2;
                            break;
                        }
                    }
                }
                if (rc != 0)
                    (void)mx->armJoinFastScanChannel(joinBSSID, rc, rb);
            }
        }
    }
    /* Always notify the SCAN state on join: when leaveWCLNetwork's discovery
     * scan ended via the early-return path above, ic_state is already SCAN
     * without an active hw scan; handleNewState(S_SCAN) is what sets
     * fScanPending and starts the fresh (targeted) scan for this join. */
    if (ic->ic_newstate(ic, IEEE80211_S_SCAN, -1)) {
        joinPending = false;
        joinTimer->cancelTimeout();
        ic->ic_wcl_join_requested = false;
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::resumeWCLJoin()
{
    if (!joinDeferred || wclStopping)
        return;
    AirportWCL::JoinRequest join = deferredJoin;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinDeferred = joinPending = false;
    joinTimer->cancelTimeout();
    IOReturn status = startWCLJoin(join);
    explicit_bzero(&join, sizeof(join));
    if (status != kIOReturnSuccess) {
        joinPending = true;
        finishWCLJoin(1, 0, status);
    }
}

void AirportMtk7922SkywalkInterface::finishWCLJoin(uint16_t status, uint16_t reason, IOReturn driverStatus)
{
    if (!joinPending)
        return;
    AirportWCL::ConnectionEvent event = {};
    event.status = status;
    event.reason = reason;
    memcpy(event.peers[0].bssid, joinBSSID, 6);
    event.peers[0].driverStatus = driverStatus;
    joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    if (status == 0) {
        gWclFinishOk++;
        wclLastAssocTick = mach_absolute_time();
    } else {
        gWclFinishFail++;
    }
    gWclConnectPost++;
    {
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL)
            mx->noteEvent("WCLfin st=%u r=%u b=%02x%02x%02x%02x%02x%02x",
                          (unsigned)status, (unsigned)reason,
                          joinBSSID[0], joinBSSID[1], joinBSSID[2],
                          joinBSSID[3], joinBSSID[4], joinBSSID[5]);
    }
    publishWCLDebug(status == 0 ? "finish-ok" : "finish-fail");
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (instance && instance->getAwdlInterface())
        instance->enableVirtualInterface(instance->getAwdlInterface());
#endif
    instance->postMessage(this, AirportWCL::ConnectComplete, &event, sizeof(event), true);
    if (status) {
        portAuthorized = false;
        updateWCLLinkQuality(true);
        ieee80211com *ic = fHalService->get80211Controller();
        ic->ic_wcl_join_requested = false;
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    }
}

void AirportMtk7922SkywalkInterface::wclJoinTimeout(OSObject *owner, IOTimerEventSource *)
{
    auto self = OSDynamicCast(AirportMtk7922SkywalkInterface, owner);
    if (self && !self->wclStopping) {
        gWclJoinTimeoutEvt++;
        self->finishWCLJoin(1, 1004, kIOReturnTimeout);
        self->leaveWCLNetwork();
    }
}

IOReturn AirportMtk7922SkywalkInterface::leaveWCLNetwork()
{
    ieee80211com *ic = fHalService->get80211Controller();
    portAuthorized = false;
    updateWCLLinkQuality(true);
    joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    ic->ic_wcl_join_requested = false;
    wclAssociatedBeacons = 0;
    wclBssValid = false;
    disassocIsVoluntary = true;
    ic->ic_deauth_reason = IEEE80211_REASON_AUTH_LEAVE;
    /* Tell the AP we are leaving while still associated (RUN) and before
     * ieee80211_disable_rsn()/PSK cleanup or the deferred S_SCAN transition.
     * airportd calls leave-network before power-off; previously the RUN->SCAN
     * transition sent no management frame, so the mesh AP kept our STA/key
     * session and stalled the next 4-way handshake for ~60s (and after power
     * toggle kept sending DEAUTH reason 2 for several reassociations).
     * Send DISASSOC + DEAUTH like net80211's S_INIT leave path, with short
     * TX flush delays while DMA is still active. */
    /* If the AP just sent DEAUTH r=2, net80211 has already demoted the state
     * to S_AUTH before airportd's leave request arrives.  Still send the
     * DISASSOC leave while the STA/WTBL record is present (teardownPeer runs
     * only at the S_SCAN transition): the mesh AP sees our explicit leave
     * (TXS 1/1 in ~1ms in earlier builds).  Skip the follow-up DEAUTH since
     * the AP already removed our STA entry (not ACKed/TXS). */
    bool apDeauth = wclLastDeauthEvtTick != 0 &&
        mach_absolute_time() - wclLastDeauthEvtTick < 3000000000ULL;
    if ((ic->ic_state == IEEE80211_S_RUN ||
         (ic->ic_state == IEEE80211_S_AUTH && apDeauth)) &&
        ic->ic_bss != NULL && ic->ic_send_mgmt != NULL) {
        uint8_t lbss[6];
        memcpy(lbss, ic->ic_bss->ni_bssid, 6);
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL) {
            mx->markWclLeave();
            uint32_t txs0 = mx->txsCount();
            uint32_t mgmt0 = mx->txMgmtCount();
            uint32_t fail0 = mx->txFailCount();
            uint32_t err0 = mx->txsErrCount();
            (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                      IEEE80211_FC0_SUBTYPE_DISASSOC,
                                      IEEE80211_REASON_ASSOC_LEAVE, 0);
            mx->waitLeaveTx("WCLleave dis", 60, txs0, mgmt0, fail0, err0);
            if (apDeauth) {
                mx->noteEvent("WCLleave dea-skip ap");
            } else {
                IOSleep(10);
                uint32_t txs1 = mx->txsCount();
                uint32_t mgmt1 = mx->txMgmtCount();
                uint32_t fail1 = mx->txFailCount();
                uint32_t err1 = mx->txsErrCount();
                (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                          IEEE80211_FC0_SUBTYPE_DEAUTH,
                                          IEEE80211_REASON_AUTH_LEAVE, 0);
                mx->waitLeaveTx("WCLleave dea", 60, txs1, mgmt1, fail1, err1);
                if (mx->txsCount() == txs1) {
                    /* DEAUTH did not complete TXS: send it again (the AP
                     * needs this DEAUTH to tear down the stale STA/key
                     * session). */
                    uint32_t txs2 = mx->txsCount();
                    uint32_t mgmt2 = mx->txMgmtCount();
                    uint32_t fail2 = mx->txFailCount();
                    uint32_t err2 = mx->txsErrCount();
                    (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                              IEEE80211_FC0_SUBTYPE_DEAUTH,
                                              IEEE80211_REASON_AUTH_LEAVE, 0);
                    mx->waitLeaveTx("WCLleave dea2", 80, txs2, mgmt2, fail2,
                                    err2);
                }
            }
            mx->noteEvent("WCLleave bss=%02x%02x%02x%02x%02x%02x",
                          lbss[0], lbss[1], lbss[2],
                          lbss[3], lbss[4], lbss[5]);
        } else {
            (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                      IEEE80211_FC0_SUBTYPE_DISASSOC,
                                      IEEE80211_REASON_ASSOC_LEAVE, 0);
            IOSleep(10);
            (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                      IEEE80211_FC0_SUBTYPE_DEAUTH,
                                      IEEE80211_REASON_AUTH_LEAVE, 0);
            IOSleep(30);
        }
    }
    if (ic->ic_state > IEEE80211_S_SCAN)
        ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    clearWCLPMKSA();
    ic->ic_wcl_enterprise = false;
    ic->ic_flags &= ~(IEEE80211_F_PSK | IEEE80211_F_DESBSSID);
    ic->ic_des_esslen = 0;
    bzero(ic->ic_des_essid, sizeof(ic->ic_des_essid));
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::abortWCLJoin()
{
    ieee80211com *ic = fHalService ? fHalService->get80211Controller() : NULL;
    bool joining = joinPending || joinDeferred ||
        (ic != NULL && (ic->ic_state == IEEE80211_S_AUTH ||
                        ic->ic_state == IEEE80211_S_ASSOC));
    if (joining) {
        leaveWCLNetwork();
        publishWCLDebug("abort-leave");
    } else {
        /* JOIN_ABORT cancels a pending join; if the join already completed
         * (ConnectComplete sent, link RUN), leave the active network alone.
         * A stale auto-join abort right after the second join succeeded used
         * to call leaveWCLNetwork() and drop a live link to SCAN while
         * IO80211 stayed UP -> 169.254 link-local, "no internet" (P11b). */
        publishWCLDebug("abort-noop");
    }
    instance->postMessage(this, AirportWCL::JoinAbortComplete, nullptr, 0, true);
    return kIOReturnSuccess;
}

void AirportMtk7922SkywalkInterface::handleWCLLink(bool up)
{
    if (wclStopping)
        return;
    if (up) gWclLinkUpCalls++; else gWclLinkDownCalls++;
    portAuthorized = up;
    if (up)
        wclStartupJoinSettled = true;
    if (up)
        wclLastDeauthEvtTick = 0;
    publishWCLDebug(up ? "wcl-link-up" : "wcl-link-down");
    if (!up && wclLinkIndicated) {
        AirportWCL::LinkStatusEvent event = {};
        memcpy(event.bssid, joinBSSID, sizeof(event.bssid));
        event.reason = 255;
        wclLinkIndicated = false;
        wclBssValid = false;
        instance->postMessage(this, AirportWCL::LinkStatus, &event, sizeof(event), true);
    }
    if (up && joinPending && firstBeaconNotified)
        finishWCLJoin(0, 0, kIOReturnSuccess);
    {
        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
        if (mx != NULL)
            mx->noteEvent("WCLlink up=%u jp=%u fb=%u",
                          up ? 1u : 0u, joinPending ? 1u : 0u,
                          firstBeaconNotified ? 1u : 0u);
    }
    /* Keep net80211's ifp link_state in sync with the WCL/IO80211 link
     * state.  WCL can report link-up at first beacon before the 4-way
     * handshake authorizes the port (ni_port_valid=0), so proto newstate's
     * RUN condition does not set ifp->if_link_state UP.  Without this sync a
     * later SCAN/leave sees ifp == DOWN, skips link-down notification and
     * leaves IO80211/airportd "connected" while the driver scans (P11b:
     * 169.254 link-local, no internet). */
    {
        ieee80211com *ic = fHalService ? fHalService->get80211Controller() : NULL;
        if (ic != NULL) {
            if (up && ic->ic_state == IEEE80211_S_RUN)
                ieee80211_set_link_state(ic, LINK_STATE_UP);
            else if (!up)
                ieee80211_set_link_state(ic, LINK_STATE_DOWN);
        }
    }
    updateWCLLinkQuality(true);
}

void AirportMtk7922SkywalkInterface::handleWCLEvent(int code, void *data)
{
    if (wclStopping)
        return;
    // Firmware initialization runs on systq, outside the native PostOffice gate.
    // Serialize only lifecycle notifications; never run synchronous WCL ioctls here.
    if ((code == IEEE80211_EVT_DRIVER_RESET_BEGIN || code == IEEE80211_EVT_DRIVER_READY ||
         code == IEEE80211_EVT_DRIVER_STOPPED) && !instance->getWorkQueue()->inGate()) {
        _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(12),
                                reinterpret_cast<void *>(uintptr_t(code)));
        return;
    }
    ieee80211com *ic = fHalService->get80211Controller();
    switch (code) {
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            deferWCLCountryUpdate();
            break;
        case IEEE80211_EVT_DRIVER_RESET_BEGIN: {
            portAuthorized = false;
            updateWCLLinkQuality(true);
            if (ic->ic_wcl_mac_reconfig) {
                break;
            }
            uint32_t reset = 0; // Native resetInterfacesBegin.
            instance->postMessage(this, AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            break;
        }
        case IEEE80211_EVT_DRIVER_READY:
        case IEEE80211_EVT_DRIVER_STOPPED: {
            bool ready = code == IEEE80211_EVT_DRIVER_READY;
            if (ready) gWclReadyEvt++; else gWclStoppedEvt++;
            publishWCLDebug(ready ? "driver-ready" : "driver-stopped");
            if (!ready) {
                finishWCLScan(ic->ic_wcl_mac_reconfig ? kIOReturnAborted : kIOReturnOffline);
                finishWCLJoin(1, 0, kIOReturnOffline);
                portAuthorized = false;
                updateWCLLinkQuality(true);
                ic->ic_wcl_join_requested = false;
                clearWCLPMKSA();
                ic->ic_wcl_enterprise = false;
                explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
            }
            // An address application is requested by WCL itself, not a new
            // adapter reset. Replaying firmware-load events here rotates the
            // scan MAC again and recursively restarts the card.
            if (AirportWCL::consumeMacReconfiguration(ic->ic_wcl_mac_reconfig, ready)) {
                if (ready)
                    resumeWCLJoin();
                break;
            }
            if (ready) {
                uint32_t reset = 1; // Native resetInterfacesComplete, only after HAL success.
                instance->postMessage(this, AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            }
            AirportWCL::DriverAvailability event = {};
            event.version = 3;
            event.available = ready;
            event.reason = ready ? 0xe0821803 : 0xe0821804;
            instance->postMessage(this, AirportWCL::DriverAvailable, &event, sizeof(event), true);
            if (ready)
                resumeWCLJoin();
            break;
        }
        case IEEE80211_EVT_BEACON: {
            auto beacon = static_cast<ieee80211_beacon_event *>(data);
            if (!beacon)
                break;
            gWclBeaconEvt++;
            if (joinPending || assocNotified) {
                memcpy(gWclLastBeaconBssid, beacon->node->ni_bssid, 6);
                gWclLastBeaconLen = (uint32_t)beacon->length;
                gWclLastBeaconValid = AirportWCL::validIEs(beacon->ies, beacon->length) ? 1 : 0;
                if (joinPending) gWclBeaconWhileJoin++;
                if (assocNotified) gWclBeaconAfterAssoc++;
                if (IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)) gWclBeaconMatch++;
                if (joinPending && assocNotified && !firstBeaconNotified &&
                    IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID))
                    publishWCLDebug("beacon-join");
            }
            // Retain the actual associated beacon, including its advancing TSF.
            // WCL polls BEACON_INFO to distinguish fresh reception from a stale BSS.
            if (assocNotified && (joinPending || portAuthorized) &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID) &&
                beacon->frame && beacon->frame_length >= 36 &&
                beacon->frame_length <= 0x800 &&
                (beacon->frame[0] & 0xfc) == IEEE80211_FC0_SUBTYPE_BEACON) {
                uint32_t length = uint32_t(beacon->frame_length);
                bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
                memcpy(wclBeaconInfo, &length, sizeof(length));
                memcpy(wclBeaconInfo + 4, beacon->frame, length);
                ++wclAssociatedBeacons;
                ++wclLqmBeacons;
                // WCL has no legacy LQMData instance at createLQMData().
                // Send the snapshot consumed by WCL instead of legacy 227/229.
                if (portAuthorized && (wclLqmBeacons % 8 == 0)) {
#if __IO80211_TARGET == __MAC_15_2
                    apple80211_rssi_data rssi = {};
                    if (getRSSI(&rssi) == kIOReturnSuccess) {
                        AirportWCL::SequoiaLqmUpdate update = {};
                        update.rssiValid = 1;
                        update.rssi = rssi.aggregate_rssi;
                        instance->postMessage(this, AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                    }
#else
                    AirportWCL::LqmBeaconUpdate update;
                    if (AirportWCL::makeBeaconUpdate(
                            wclLqmBeacons - wclLqmReportedBeacons, update)) {
                        instance->postMessage(this, AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                        wclLqmReportedBeacons = wclLqmBeacons;
                    }
#endif
                    updateWCLLinkQuality();
                }
            }
            if (scanPending || joinPending || ic->ic_state == IEEE80211_S_SCAN ||
                (portAuthorized && IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)))
                publishWCLBeacon(beacon->node, beacon->ies, beacon->length);
            if (joinPending && assocNotified && !firstBeaconNotified &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)) {
                AirportWCL::FirstBeaconEvent event = {};
                memcpy(event.peer.bssid, joinBSSID, 6);
                if (!wclBssValid) {
                    gWclBeaconNoBss++;
                    publishWCLDebug("beacon-no-bss");
                    break;
                }
                firstBeaconNotified = true;
                AirportWCL::LinkStatusEvent link = {};
                memcpy(link.bssid, joinBSSID, sizeof(link.bssid));
                link.up = 1;
                link.reason = 255;
                wclLinkIndicated = true;
                gWclLinkStatusUpPost++;
                gWclFirstBeaconPost++;
                {
                    MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
                    if (mx != NULL)
                        mx->noteEvent("WCLfb b=%02x%02x%02x%02x%02x%02x",
                                      joinBSSID[0], joinBSSID[1], joinBSSID[2],
                                      joinBSSID[3], joinBSSID[4], joinBSSID[5]);
                }
                publishWCLDebug("first-beacon");
                instance->postMessage(this, AirportWCL::LinkStatus, &link, sizeof(link), true);
                instance->postMessage(this, AirportWCL::FirstBeacon, &event, sizeof(event), true);
                /* NOTE: our WCL join path needs this early link-up for the
                 * framework/supplicant to proceed; deferring it until
                 * portAuthorized deadlocks the 4-way handshake (P11 test
                 * 2026-12-27: 11 joins, eapol_rx=0, airportd 10s timeout). */
                finishWCLJoin(0, 0, kIOReturnSuccess);
            }
            break;
        }
        case IEEE80211_EVT_SCAN_DONE:
            gWclScanDoneEvt++;
            if (scanPending) {
                if (scanSkipCompletion)
                    scanSkipCompletion = false;
                else {
                    scanCompleted = true;
                    scanSource->setTimeoutMS(0);
                }
            }
            /* First join can happen before the scan tree contains every node
             * of the ESS (airportd chooses .29 by RSSI, while the fast node
             * .54 appears only in the join-triggered scan).  SCAN_DONE is
             * dispatched at the start of net80211's end-scan before it calls
             * ieee80211_node_choose_bss(), so re-rank here and update the
             * target BSSID/DESBSSID before AUTH is selected. */
            {
            uint8_t pinNow[6] = {};
            {
                MtkMwx *mxp = OSDynamicCast(MtkMwx, fHalService);
                if (mxp != NULL)
                    mxp->getBssidPin(pinNow);
            }
            bool pinnedNow = (pinNow[0] | pinNow[1] | pinNow[2] |
                              pinNow[3] | pinNow[4] | pinNow[5]) != 0;
            /* After a single-channel fast scan only that channel has fresh
             * beacons; restrict re-ranking to it so an old node on another
             * channel (e.g. .53 ch44) cannot pull the join away from the
             * freshly scanned target's channel (e.g. boot join .29 ch149
             * discovering .54 on ch149). */
            MtkMwx *mxFast = OSDynamicCast(MtkMwx, fHalService);
            uint8_t fastCh = mxFast != NULL ? mxFast->joinFastScanChan() : 0;
            if (!pinnedNow && wclStartupJoinSettled && !wclReselectDisabled &&
                joinPending && !assocNotified &&
                ic->ic_state == IEEE80211_S_SCAN &&
                ic->ic_des_esslen > 0) {
                AirportWCL::JoinRequest cur = {};
                uint32_t sl = ic->ic_des_esslen;
                if (sl > sizeof(cur.ssid))
                    sl = sizeof(cur.ssid);
                memcpy(cur.bssid, joinBSSID, 6);
                cur.ssidLength = sl;
                memcpy(cur.ssid, ic->ic_des_essid, sl);
                uint8_t sel[6];
                char info[192] = {};
                if (wclSelectBetterBss(ic, cur, sel, info, sizeof(info),
                                       NULL, NULL, fastCh) &&
                    !IEEE80211_ADDR_EQ(sel, joinBSSID)) {
                    memcpy(joinBSSID, sel, 6);
                    memcpy(gWclJoinBssid, sel, 6);
                    memcpy(ic->ic_des_bssid, sel, 6);
                    ic->ic_flags |= IEEE80211_F_DESBSSID;
                    gWclJoinSelCount++;
                    {
                        MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
                        if (mx != NULL)
                            mx->noteEvent("WCLresel sel=%02x%02x%02x%02x%02x%02x",
                                          sel[0], sel[1], sel[2], sel[3],
                                          sel[4], sel[5]);
                    }
                    if (instance != NULL) {
                        OSString *str = OSString::withCString(info);
                        if (str != NULL) {
                            mtkDiagSetProp(instance, "MtkWclJoinSel", str);
                            str->release();
                        }
                    }
                }
            }
            }
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE:
            gWclAssocEvt++;
            if (joinPending && !assocNotified) {
                AirportWCL::AssociationEvent event = {};
                event.status = ic->ic_assoc_status;
                memcpy(event.bssid, joinBSSID, 6);
                event.driverStatus = event.status ? kIOReturnError : kIOReturnSuccess;
                assocNotified = !event.status;
                if (event.status) gWclAssocEvtFail++; else gWclAssocEvtOk++;
                {
                    MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
                    if (mx != NULL)
                        mx->noteEvent("WCLassoc st=%u b=%02x%02x%02x%02x%02x%02x",
                                      (unsigned)event.status,
                                      joinBSSID[0], joinBSSID[1], joinBSSID[2],
                                      joinBSSID[3], joinBSSID[4], joinBSSID[5]);
                }
                publishWCLDebug("assoc-evt");
                instance->postMessage(this, AirportWCL::AssocComplete, &event, sizeof(event), true);
                if (event.status)
                    finishWCLJoin(event.status, 0, kIOReturnError);
            }
            break;
        case IEEE80211_EVT_STA_DEAUTH: {
            gWclDeauthEvt++;
            wclLastDeauthEvtTick = mach_absolute_time();
            {
                MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
                if (mx != NULL) {
                    uint8_t sa[6] = {}, b3[6] = {}, cur[6] = {};
                    uint32_t rn = gMtkLastDeauthRawLen < 40 ? gMtkLastDeauthRawLen : 40;
                    if (rn >= 16) memcpy(sa, gMtkLastDeauthRaw + 10, 6);
                    if (rn >= 22) memcpy(b3, gMtkLastDeauthRaw + 16, 6);
                    if (ic->ic_bss != NULL)
                        memcpy(cur, ic->ic_bss->ni_bssid, 6);
                    mx->noteEvent("WCLd r=%u st=%u sa=%02x%02x%02x%02x%02x%02x b=%02x%02x%02x cur=%02x%02x%02x",
                                  (unsigned)gMtkLastDeauthReason,
                                  (unsigned)gMtkLastDeauthState,
                                  sa[0], sa[1], sa[2], sa[3], sa[4], sa[5],
                                  b3[0], b3[1], b3[2],
                                  cur[0], cur[1], cur[2]);
                }
            }
            publishWCLDebug("deauth");
            {
                MtkMwx *mx = OSDynamicCast(MtkMwx, fHalService);
                if (mx != NULL)
                    mx->noteDeauthForFastScan(gMtkLastDeauthReason);
                bool early = (gMtkLastDeauthReason == 2 ||
                              gMtkLastDeauthReason == 15) &&
                    wclLastAssocTick != 0 &&
                    mach_absolute_time() - wclLastAssocTick < 6000000000ULL;
                if (early) {
                    wclReselectDisabled = true;
                }
                if (early && ic->ic_bss != NULL) {
                    uint8_t fb[6];
                    memcpy(fb, ic->ic_bss->ni_bssid, 6);
                    if (mx != NULL)
                        mx->noteEvent("WCLresel off=fail b=%02x%02x%02x%02x%02x%02x",
                                      fb[0], fb[1], fb[2], fb[3], fb[4], fb[5]);
                    if (memcmp(fb, wclFailBssid, 6) == 0) {
                        wclFailCount++;
                    } else {
                        memcpy(wclFailBssid, fb, 6);
                        wclFailCount = 1;
                    }
                    if (mx != NULL)
                        mx->noteEvent("WCLd fail=%u b=%02x%02x%02x%02x%02x%02x",
                                      (unsigned)wclFailCount,
                                      fb[0], fb[1], fb[2], fb[3], fb[4], fb[5]);
                } else if (!early) {
                    wclFailCount = 0;
                }
            }
            portAuthorized = false;
            updateWCLLinkQuality(true);
            AirportWCL::DeauthEvent event = {};
            event.reason = ic->ic_deauth_reason;
            if (ic->ic_bss)
                memcpy(event.bssid, ic->ic_bss->ni_bssid, 6);
            instance->postMessage(this, AirportWCL::Deauth, &event, sizeof(event), true);
            finishWCLJoin(1, event.reason, kIOReturnOffline);
            break;
        }
        default: break;
    }
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_VALID_CHANNEL_COUNT(unsigned long *count)
{
    if (!count)
        return kIOReturnBadArgument;
    *count = 0;
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX; ++i)
        if (isset(ic->ic_chan_active, i))
            ++*count;
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *data)
{
    if (!data)
        return kIOReturnBadArgument;
#if __IO80211_TARGET == __MAC_15_2
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    if (bytes[6]) {
        if (bytes[8])
            setCurrentApAddress(reinterpret_cast<ether_addr *>(data));
        if (bytes[7])
            setLinkState(kIO80211NetworkLinkUp, 0, false, 0);
    } else {
        uint32_t debounce = AirportWCL::read32(bytes + 12);
        setCurrentApAddress(nullptr);
        setLinkState(kIO80211NetworkLinkDown, 0, debounce != 0, debounce);
    }
    IOReturn status = kIOReturnSuccess;
#else
    IOReturn status = IO80211InfraInterface::setWCL_LINK_STATE_UPDATE(data);
#endif
    if (status == kIOReturnSuccess)
        updateWCLLinkQuality(true);
    return status;
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_BSS_INFO(apple80211_beacon_msg *data)
{
    if (!data)
        return kIOReturnBadArgument;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(5), data);
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(6), data);
}

IOReturn AirportMtk7922SkywalkInterface::copyWCLExtendedBss(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    if (!data || !ic->ic_bss || ic->ic_state != IEEE80211_S_RUN)
        return kIOReturnNotReady;
    static_assert(sizeof(apple80211_rate_set_data) == 0xbc, "Extended BSS rates size");
    static_assert(sizeof(apple80211_mcs_index_set_data) == 0x10, "Extended BSS MCS size");
    auto bytes = static_cast<uint8_t *>(data);
#if __IO80211_TARGET == __MAC_15_2
    bzero(bytes, 0x1e0);
#else
    bzero(bytes, 0x214);
#endif
    IOReturn status = getRATE_SET(reinterpret_cast<apple80211_rate_set_data *>(bytes));
    if (status)
        return status;
    status = getMCS_INDEX_SET(reinterpret_cast<apple80211_mcs_index_set_data *>(bytes + 0xbc));
    if (status)
        return status;
    apple80211_vht_mcs_index_set_data vht = {};
    vht.version = APPLE80211_VERSION;
    vht.mcs_map = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_VHT)
        vht.mcs_map = ic->ic_bss->ni_vht_mcsinfo.tx_mcs_map;
    memcpy(bytes + 0xcc, &vht, sizeof(vht));
    // Native updateMCSSet uses version + a 16-bit HE MCS/NSS map (8 bytes).
    uint32_t heVersion = APPLE80211_VERSION;
    uint16_t heMap = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_HE) {
        bool wide = ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_160;
        heMap = htole16(ieee80211_he_mcs_intersection(
            le16toh(wide ? ic->ic_he_mcs_nss_supp.rx_mcs_160 : ic->ic_he_mcs_nss_supp.rx_mcs_80),
            le16toh(wide ? ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_160 : ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_80)));
    }
    memcpy(bytes + 0xd4, &heVersion, sizeof(heVersion));
    memcpy(bytes + 0xd8, &heMap, sizeof(heMap));
    if (ic->ic_flags & IEEE80211_F_RSNON)
#if __IO80211_TARGET == __MAC_15_2
        ieee80211_add_rsn(bytes + 0xdd, ic, ic->ic_bss);
#else
        ieee80211_add_rsn(bytes + 0x113, ic, ic->ic_bss);
#endif
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_UPDATE_FAST_LANE(apple80211_fastlane *data)
{
    if (!data)
        return kIOReturnBadArgument;
    /*
     * Cisco/Apple Fast Lane: macOS asks the driver to enable it right after
     * the association completes when the AP advertises it (e.g. Aironet 3800).
     * This adapter has no Fast Lane QoS marking, but returning an error here
     * makes WCL treat it as "Update Bss fail" and tear the link down ~0.4 s
     * after LINK_STATE_IS_UP. Accept the request and ignore it.
     */
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    // No low-latency or P2P session is implemented by this adapter.
    bzero(data, 4);
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_CHANNELS_INFO(apple80211ChannelInfo *data)
{
    if (!data)
        return kIOReturnBadArgument;
    auto info = reinterpret_cast<AirportWCL::ChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX && info->count < 400; ++i) {
        if (!isset(ic->ic_chan_active, i))
            continue;
        const ieee80211_channel *channel = &ic->ic_channels[i];
        auto &entry = info->channels[info->count++];
        entry.channel = i;
        entry.channelSpec = uint16_t(i | (IEEE80211_IS_CHAN_5GHZ(channel) ? 0xd000 : 0x1000));
        if (channel->ic_flags & IEEE80211_CHAN_DFS)
            entry.flags |= 2;
        if (channel->ic_flags & IEEE80211_CHAN_PASSIVE)
            entry.flags |= 4;
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, 3);
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportMtk7922SkywalkInterface::getCHANNELS_INFO(apple80211_channels_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(13), data);
}

IOReturn AirportMtk7922SkywalkInterface::copyWCLChannels(void *data)
{
    auto info = static_cast<AirportWCL::NativeChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i <= IEEE80211_CHAN_MAX; ++i) {
        const ieee80211_channel *channel = &ic->ic_channels[i];
        if (!isset(ic->ic_chan_active, i) || !channel->ic_freq)
            continue;
        AirportWCL::appendChannel(*info, i, IEEE80211_IS_CHAN_5GHZ(channel),
            channel->ic_flags & IEEE80211_CHAN_DFS,
            channel->ic_flags & IEEE80211_CHAN_PASSIVE,
            IEEE80211_IS_CHAN_HT40(channel) || IEEE80211_IS_CHAN_VHT40(channel),
            IEEE80211_IS_CHAN_VHT80(channel));
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, sizeof(country.cc));
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportMtk7922SkywalkInterface::getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(14), data);
}

IOReturn AirportMtk7922SkywalkInterface::copyWCLTrafficCounters(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    uint64_t timestamp;
    absolutetime_to_nanoseconds(mach_absolute_time(), &timestamp);
    const auto counters = AirportWCL::makeTrafficCounters(
        ic->ic_wcl_tx_packets, ic->ic_wcl_rx_packets, timestamp);
    memcpy(data, &counters, sizeof(counters));
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922SkywalkInterface::setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(15), data);
}
#endif

#ifdef AIRPORT_WCL
IOReturn AirportMtk7922SkywalkInterface::getBEACON_INFO(apple80211_beacon_info_t *data)
{
    if (!_fCommandGate || !data)
        return kIOReturnNotReady;
    return _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(7), data);
}
#endif
