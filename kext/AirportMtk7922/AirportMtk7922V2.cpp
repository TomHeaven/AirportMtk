//
//  AirportMtk7922V2.cpp
//  AirportMtk7922-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#include "AirportMtk7922V2.hpp"
#include <HAL/MtkBuildDiag.hpp>
#include <IOKit/IOMessage.h>
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
#define AirportItlwm AirportMtk7922
#include "awdl/MtkAwdlInterface.hpp"
#undef AirportItlwm
#include <HAL/MtkAwdlDiagnostics.hpp>
unsigned int mtk_awdl_diagnostics_armed;
bool mtkAwdlTahoeAbiMatches();
extern "C" void mtkAwdlAbiDiag(IOService *target);
#endif
#include <mach/mach_time.h>
#include <sys/_netstat.h>
#include <crypto/sha1.h>
#include <net80211/ieee80211_priv.h>
#include <net80211/ieee80211_var.h>

#include "AirportMtk7922SkywalkInterface.hpp"
#include "MtkPCIEDeviceWrapper.hpp"

#define super IO80211Controller
OSDefineMetaClassAndStructors(AirportMtk7922, IO80211Controller);
OSDefineMetaClassAndStructors(MtkTimeout, OSObject)

IO80211WorkQueue *gMtkWorkloop;
IOCommandGate *gMtkCommandGate;
extern int gMtkIdlePollUs;   /* MtkMwx.cpp: idle RX poll interval (us) */

void AirportMtk7922::releaseAll()
{
#ifdef AIRPORT_WCL
    if (fNetIf)
        static_cast<AirportMtk7922SkywalkInterface *>(fNetIf)->stopWCL();
    OSSafeReleaseNULL(driverFaultReporter);
    OSSafeReleaseNULL(driverCoreFaultReporter);
    OSSafeReleaseNULL(driverFaultStream);
    OSSafeReleaseNULL(driverLogger);
    if (driverSnapshotsPipeStarted) {
        driverSnapshotsPipe->CCPipe::stopPipe();
        driverSnapshotsPipeStarted = false;
    }
    if (driverDataPathPipeStarted) {
        driverDataPathPipe->CCPipe::stopPipe();
        driverDataPathPipeStarted = false;
    }
    if (driverLogPipeStarted) {
        driverLogPipe->CCPipe::stopPipe();
        driverLogPipeStarted = false;
    }
#endif
    OSSafeReleaseNULL(driverLogPipe);
    OSSafeReleaseNULL(driverDataPathPipe);
    OSSafeReleaseNULL(driverSnapshotsPipe);
#ifndef AIRPORT_WCL
    OSSafeReleaseNULL(driverFaultReporter);
#endif
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (awdlRxTimer) {
        awdlRxTimer->cancelTimeout();
        awdlRxTimer->disable();
        if (gMtkWorkloop)
            gMtkWorkloop->removeEventSource(awdlRxTimer);
        awdlRxTimer->release();
        awdlRxTimer = nullptr;
    }
    if (awdlRegistrationLock) {
        IOLockFree(awdlRegistrationLock);
        awdlRegistrationLock = nullptr;
    }
    fAwdlIf = nullptr;
#endif
    if (fHalService) {
        fHalService->release();
        fHalService = NULL;
    }
    if (gMtkWorkloop) {
        if (gMtkCommandGate) {
//            gMtkCommandGate->disable();
            gMtkWorkloop->removeEventSource(gMtkCommandGate);
            gMtkCommandGate->release();
            gMtkCommandGate = NULL;
        }
        if (scanSource) {
            scanSource->cancelTimeout();
            scanSource->disable();
            gMtkWorkloop->removeEventSource(scanSource);
            scanSource->release();
            scanSource = NULL;
        }
        if (fWatchdogWorkLoop && watchdogTimer) {
            watchdogTimer->cancelTimeout();
            fWatchdogWorkLoop->removeEventSource(watchdogTimer);
            watchdogTimer->release();
            watchdogTimer = NULL;
            if (rxPollTimer) {
                rxPollTimer->cancelTimeout();
                rxPollTimer->disable();
                fWatchdogWorkLoop->removeEventSource(rxPollTimer);
                rxPollTimer->release();
                rxPollTimer = NULL;
            }
            fWatchdogWorkLoop->release();
            fWatchdogWorkLoop = NULL;
        }
        gMtkWorkloop->release();
        gMtkWorkloop = NULL;
    }
    unregistPM();
}

void AirportMtk7922::
eventHandler(struct ieee80211com *ic, int msgCode, void *data)
{
    AirportMtk7922 *that = OSDynamicCast(AirportMtk7922, ic->ic_ac.ac_if.controller);
#ifdef AIRPORT_WCL
    if (!that)
        return;
    if (!that->fNetIf)
        return;
    static_cast<AirportMtk7922SkywalkInterface *>(that->fNetIf)->handleWCLEvent(msgCode, data);
    return;
#else
    IO80211SkywalkInterface *interface = that->fNetIf;
    if (!interface)
        return;
    switch (msgCode) {
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE:
            interface->postMessage(APPLE80211_M_ASSOC_DONE, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_DEAUTH:
            /* Reason 34 (AP low-ack deauth) is handled transparently by the
             * fast re-auth + link-down guard in setLinkStatus(); telling
             * airportd would make it DISASSOCIATE our freshly recovered
             * link and force a full 5s scan. */
            if (ic->ic_deauth_reason == 34)
                break;
            interface->postMessage(APPLE80211_M_DEAUTH_RECEIVED, NULL, 0, 0);
            break;
        default:
            break;
    }
#endif
}

void AirportMtk7922::watchdogAction(IOTimerEventSource *timer)
{
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    (*ifp->if_watchdog)(ifp);
    watchdogTimer->setTimeoutMS(kWatchDogTimerPeriod);
}

/* P5: adaptive RX/scan poll tick: 2ms when idle, 100us when work was done
 * (interrupts masked; drive RX rings by polling).  Note: 500us idle poll
 * was tested 2026-12-23 and lowered TCP throughput (~1.5 -> 0.5 MB/s) while
 * ping RTT was unchanged; keep 2ms. */
void AirportMtk7922::rxPollAction(IOTimerEventSource *timer)
{
    int work = 0;
    if (fHalService)
        work = fHalService->pollRx();
    if (fGuardLinkDown) {
        uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now >= fGuardLinkDownTick ?
                                    now - fGuardLinkDownTick : 0, &ns);
        if (ns > 800000000ULL) {
            struct ieee80211com *ic = fHalService ?
                fHalService->get80211Controller() : NULL;
            fGuardLinkDown = false;
            bool recovered = ic != NULL && ic->ic_state == IEEE80211_S_RUN &&
                             ic->ic_bss != NULL && ic->ic_bss->ni_port_valid;
            if (!recovered && ic != NULL && fNetIf != NULL) {
                struct _ifnet *ifq = &ic->ic_ac.ac_if;
#ifdef __PRIVATE_SPI__
                if (bsdInterface) {
                    bsdInterface->stopOutputThread();
                    bsdInterface->flushOutputQueue();
                }
#endif
                ifq_flush(&ifq->if_snd);
                mq_purge(&ic->ic_mgtq);
                getCommandGate()->runAction(setLinkStateGated,
                    (void *)kIO80211NetworkLinkDown,
                    (void *)(uintptr_t)fGuardedReason);
            }
        }
    }
    if (rxPollTimer) {
        if (work > 0)
            rxPollTimer->setTimeoutUS(100);
        else if (gMtkIdlePollUs > 0)
            rxPollTimer->setTimeoutUS((UInt32)gMtkIdlePollUs);
        else
            rxPollTimer->setTimeoutMS(1);
    }
}

void AirportMtk7922::fakeScanDone(OSObject *owner, IOTimerEventSource *sender)
{
    UInt32 msg = 0;
    AirportMtk7922 *that = (AirportMtk7922 *)owner;
    /* P5 sleep/wake: never post IO80211 messages while the controller is
     * powered down or still in a power transition.  A stale scan timer that
     * fires after wake (before the interface is re-enabled) trapped inside
     * IO80211Family postMessage. */
    if (that->pmPowerState != kPowerStateOn || that->fNetIf == NULL ||
        that->fHalService == NULL) {
        that->fScanDoneWait = 0;
        return;
    }
    MtkMwx *mx = OSDynamicCast(MtkMwx, that->fHalService);
    if (mx != NULL && !mx->scanMsgAllowed()) {
        that->fScanDoneWait = 0;
        return;
    }
    /* P8: setSCAN_REQ() starts an associated background scan; keep SCAN_DONE
     * deferred until the firmware bgscan has finished (bounded to 6s) so a
     * single airportd/CoreWLAN/locationd scan reads the refreshed node tree
     * instead of stale partial results. */
    if (mx != NULL && mx->bgscanBusy() && that->fScanDoneWait < 60) {
        that->fScanDoneWait++;
        that->fScanDoneDefers++;
        if (sender != NULL)
            sender->setTimeoutMS(100);
        return;
    }
#ifdef AIRPORT_WCL
    /* WCL-driven scans complete via their own ScanDone message.  Legacy
     * setSCAN_REQ() P2P/locationd scans still need the classic
     * APPLE80211_M_SCAN_DONE notification; previously this branch returned
     * after completeWCLScan() (a no-op when no WCL scan is pending), so
     * IO80211 ScanManager waited for its 14-20s timeout and kept the radio
     * in scan state, delaying association/DHCP during AirDrop browsing. */
    if (static_cast<AirportMtk7922SkywalkInterface *>(that->fNetIf)->wclScanPending()) {
        that->fScanDoneWait = 0;
        static_cast<AirportMtk7922SkywalkInterface *>(that->fNetIf)->completeWCLScan();
        return;
    }
#endif
    that->fScanDonePosts++;
    {
        char dg[80];
        snprintf(dg, sizeof(dg), "defers=%u posts=%u last_wait=%u",
                 (unsigned)that->fScanDoneDefers,
                 (unsigned)that->fScanDonePosts,
                 (unsigned)that->fScanDoneWait);
        mtkDiagSetProp(that, "MtkScanDoneDefer", dg);
    }
    that->fScanDoneWait = 0;
    that->fNetIf->postMessage(APPLE80211_M_SCAN_DONE, &msg, 4, 0);
}

bool AirportMtk7922::init(OSDictionary *properties)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    bool ret = super::init(properties);
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    awdlRegistrationLock = ret ? IOLockAlloc() : nullptr;
    awdlStopping = false;
    fAwdlIf = nullptr;
    fAwdlEnabled = false;
#endif
    awdlSyncEnable = true;
    power_state = 0;
    fGuardLinkDown = false;
    fGuardLinkDownTick = 0;
    fGuardedReason = 0;
    rxPollTimer = NULL;
    scanSource = NULL;
    fScanDoneWait = 0;
    fScanDoneDefers = 0;
    fScanDonePosts = 0;
#ifdef AIRPORT_WCL
    driverLogger = NULL;
    driverFaultStream = NULL;
    driverCoreFaultReporter = NULL;
    driverFaultReporter = NULL;
#endif
    powerOnThreadCall = NULL;
    powerOffThreadCall = NULL;
    powerWakeThreadCall = NULL;
    pmPolicyMaker = NULL;
    pmPowerState = kPowerStateOn;
    memset(geo_location_cc, 0, sizeof(geo_location_cc));
    return ret;
}

IOService* AirportMtk7922::probe(IOService *provider, SInt32 *score)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    MtkPCIEDeviceWrapper *wrapper = OSDynamicCast(MtkPCIEDeviceWrapper, provider);
    if (!wrapper) {
        XYLog("%s Not a MtkPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    pciNub = wrapper->pciNub;
    fHalService = wrapper->fHalService;
    if (!pciNub || !fHalService) {
        XYLog("%s Not a valid MtkPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    return super::probe(provider, score);
}

#define LOWER32(x)  ((uint64_t)(x) & 0xffffffff)
#define HIGHER32(x) ((uint64_t)(x) >> 32)

bool AirportMtk7922::
initCCLogs()
{
    CCPipeOptions driverLogOptions = { 0 };
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 1;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "Mtk7922_Logs", sizeof(driverLogOptions.file_name));
    snprintf(driverLogOptions.name, sizeof(driverLogOptions.name), "wlan%d", 0);
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = 0x1000000;
    driverLogOptions.pad10 = 2;
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverLogPipe = CCPipe::withOwnerNameCapacity(this, "com.tomheaven.AirportMtk7922", "DriverLogs", &driverLogOptions);
    XYLog("%s driverLogPipeRet %d\n", __FUNCTION__, driverLogPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverLogPipe || !getWorkLoop())
        return false;
    driverLogPipeStarted = driverLogPipe->CCPipe::startPipe();
    if (!driverLogPipeStarted)
        return false;
    {
        CCStreamOptions loggerOptions = {};
        CCStream *logger = CCStream::withPipeAndName(driverLogPipe, "AirportMtk7922", &loggerOptions);
        driverLogger = OSDynamicCast(CCLogStream, logger);
        if (!driverLogger) {
            OSSafeReleaseNULL(logger);
            return false;
        }
    }
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 0;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "AppleBCMWLAN_Datapath", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = HIGHER32(0x202800000);
    driverLogOptions.pad10 = LOWER32(0x202800000);
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverDataPathPipe = CCPipe::withOwnerNameCapacity(this, "com.tomheaven.AirportMtk7922", "DatapathEvents", &driverLogOptions);
    XYLog("%s driverDataPathPipeRet %d\n", __FUNCTION__, driverDataPathPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverDataPathPipe)
        return false;
    driverDataPathPipeStarted = driverDataPathPipe->CCPipe::startPipe();
    if (!driverDataPathPipeStarted)
        return false;
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0x200000001;
    driverLogOptions.log_data_type = 2;
    strlcpy(driverLogOptions.file_name, "StateSnapshots", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.name, "0", sizeof(driverLogOptions.name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pipe_size = 128;
    driverSnapshotsPipe = CCPipe::withOwnerNameCapacity(this, "com.tomheaven.AirportMtk7922", "StateSnapshots", &driverLogOptions);
    XYLog("%s driverSnapshotsPipeRet %d\n", __FUNCTION__, driverSnapshotsPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverSnapshotsPipe)
        return false;
    driverSnapshotsPipeStarted = driverSnapshotsPipe->CCPipe::startPipe();
    if (!driverSnapshotsPipeStarted)
        return false;
#endif

    CCStreamOptions faultReportOptions = { 0 };
    faultReportOptions.stream_type = 1;
    faultReportOptions.console_level = 0xFFFFFFFFFFFFFFFF;
#ifdef AIRPORT_WCL
    driverFaultStream = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
    {
        CCDataStream *dataStream = OSDynamicCast(CCDataStream, driverFaultStream);
        if (!dataStream || !gMtkWorkloop) {
            return false;
        }
        driverCoreFaultReporter = CCFaultReporter::withStreamWorkloop(dataStream, gMtkWorkloop);
        if (!driverCoreFaultReporter) {
            return false;
        }
        driverFaultReporter = IO80211FaultReporter::allocWithParams(driverCoreFaultReporter);
        if (!OSDynamicCast(CommonFaultReporter, driverFaultReporter)) {
            return false;
        }
    }
#else
    driverFaultReporter = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
#endif
    XYLog("%s driverFaultReporterRet %d\n", __FUNCTION__, driverFaultReporter != NULL);
    return driverLogPipe && driverDataPathPipe && driverSnapshotsPipe && driverFaultReporter;
}

bool AirportMtk7922::start(IOService *provider)
{
#ifdef AIRPORT_WCL
#if __IO80211_TARGET == __MAC_15_2
    if (version_major != 24 || version_minor < 2)
        return false;
#endif
#endif
    XYLog("%s\n", __PRETTY_FUNCTION__);
    struct IOSkywalkEthernetInterface::RegistrationInfo registInfo;
    int boot_value = 0;
    /*
     * P2：默认不发布 Wi-Fi/BSD 接口（publishIf=false）。原因：本 stub 曾先于 Intel
     * AirportItlwm 注册并被 SystemConfiguration 固化为 en1（CoreWLAN 默认口），而
     * 系统 Wi-Fi 菜单只扫默认口，stub 尚未实现扫描（setSCAN_REQ 返回 22）→ 表现为
     * “扫不到任何网络”；延时 3 秒也改不了 NetworkInterfaces.plist 里已固化的
     * en1↔IOPathMatch 映射。P2 阶段只做硬件 bring-up（IORegistry 的 Mtk* 属性照常
     * 上报），不发布接口，Intel 网卡保持默认/唯一 Wi-Fi。启动参数 -mtkif 可强制发布
     * 接口（P3 实现扫描后改为默认发布）。
     */
    /* P3：扫描已实现（net80211 节点树可由 getSCAN_RESULT 枚举）→ 默认发布接口；
     * 调试时可用启动参数 -mtknone 关闭发布（回到仅 Intel 一个 Wi-Fi 口）。 */
    bool publishIf = !PE_parse_boot_argn("-mtknone", &boot_value, sizeof(boot_value));

    UInt8 builtIn = 0;
    setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));
    setProperty("DriverKitDriver", kOSBooleanFalse);
#ifdef AIRPORT_WCL
    if (!initCCLogs()) {
        MTK_ERR("CCLog init fail\n");
        releaseAll();
        return false;
    }
#endif
    if (!super::start(provider)) {
#ifdef AIRPORT_WCL
        releaseAll();
#endif
        return false;
    }
    pciNub->setBusMasterEnable(true);
    pciNub->setIOEnable(true);
    pciNub->setMemoryEnable(true);
    /* (itlwm wrote PCI config byte 0x41 here — an Intel-specific register.
     *  Removed for MT7922; P2 will add the MT7922-specific init.) */
    if (pciNub->requestPowerDomainState(kIOPMPowerOn,
                                        (IOPowerConnection *) getParentEntry(gIOPowerPlane), IOPMLowestState) != IOPMNoErr) {
        super::stop(provider);
        return false;
    }
    if (initPCIPowerManagment(pciNub) == false) {
        super::stop(pciNub);
        return false;
    }
    if (gMtkWorkloop == NULL) {
        XYLog("No gMtkWorkloop!!\n");
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    gMtkCommandGate = IOCommandGate::commandGate(this, (IOCommandGate::Action)AirportMtk7922::tsleepHandler);
    if (gMtkCommandGate == 0) {
        XYLog("No command gate!!\n");
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    gMtkWorkloop->addEventSource(gMtkCommandGate);
    const IONetworkMedium *primaryMedium;
    if (!createMediumTables(&primaryMedium) ||
        !setCurrentMedium(primaryMedium) || !setSelectedMedium(primaryMedium)) {
        MTK_ERR("setup medium fail\n");
        releaseAll();
        return false;
    }
    fHalService->initWithController(this, gMtkWorkloop, gMtkCommandGate);
    fHalService->get80211Controller()->ic_event_handler = eventHandler;
    
    if (PE_parse_boot_argn("-novht", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOVHT;
    if (PE_parse_boot_argn("-noht40", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOHT40;
    
    if (!fHalService->attach(pciNub)) {
        MTK_ERR("attach fail\n");
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    if (!publishIf) {
        setProperty("MtkInterface", "disabled-p2");
        XYLog("%s: P2: Wi-Fi interface publishing disabled (-mtkif not set); Intel keeps default Wi-Fi\n",
              __FUNCTION__);
        registerService();
        return true;
    }
    setProperty("MtkInterface", "enabled");
    fWatchdogWorkLoop = IOWorkLoop::workLoop();
    if (fWatchdogWorkLoop == NULL) {
        MTK_ERR("init watchdog workloop fail\n");
        fHalService->detach(pciNub);
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    watchdogTimer = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportMtk7922::watchdogAction));
    if (!watchdogTimer) {
        MTK_ERR("init watchdog fail\n");
        fHalService->detach(pciNub);
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    fWatchdogWorkLoop->addEventSource(watchdogTimer);
    rxPollTimer = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportMtk7922::rxPollAction));
    if (!rxPollTimer) {
        MTK_ERR("init rxPollTimer fail\n");
        fHalService->detach(pciNub);
        super::stop(pciNub);
        releaseAll();
        return false;
    }
    fWatchdogWorkLoop->addEventSource(rxPollTimer);
    scanSource = IOTimerEventSource::timerEventSource(this, &fakeScanDone);
    gMtkWorkloop->addEventSource(scanSource);
    scanSource->enable();

    fNetIf = new AirportMtk7922SkywalkInterface;
#ifdef AIRPORT_WCL
    if (!fNetIf || !static_cast<AirportMtk7922SkywalkInterface *>(fNetIf)->init(this)) {
#else
    if (!fNetIf->init(this)) {
#endif
        MTK_ERR("Skywalk interface init fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    fNetIf->setInterfaceRole(1);
    fNetIf->setInterfaceId(1);

#ifndef AIRPORT_WCL
    if (!initCCLogs()) {
        MTK_ERR("CCLog init fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
#endif
    if (!fNetIf->attach(this)) {
        MTK_ERR("attach to service fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    if (!attachInterface(fNetIf, this)) {
        MTK_ERR("attach to interface fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    if (!IONetworkController::attachInterface((IONetworkInterface **)&bsdInterface,
#ifdef AIRPORT_WCL
                                             false
#else
                                             true
#endif
                                             )) {
        MTK_ERR("attach to IONetworkController interface fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
    memset(&registInfo, 0, sizeof(registInfo));
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        MTK_ERR("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
#ifndef AIRPORT_WCL
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        MTK_ERR("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        return false;
    }
#endif
    fNetIf->mExpansionData->fRegistrationInfo = (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo = (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
#ifdef AIRPORT_WCL
    if (!fNetIf->mExpansionData->fRegistrationInfo || !fNetIf->mExpansionData2->fRegistrationInfo) {
        super::stop(provider);
        releaseAll();
        return false;
    }
#endif
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registInfo, sizeof(registInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registInfo, sizeof(registInfo));
    if (fNetIf->getInterfaceRole() == 1)
        fNetIf->deferBSDAttach(true);
#ifdef AIRPORT_WCL
    if (!fNetIf->start(this)) {
        super::stop(provider);
        releaseAll();
        return false;
    }
#else
    fNetIf->start(this);
#endif
    
    setLinkStatus(kIONetworkLinkValid);
    if (TAILQ_EMPTY(&fHalService->get80211Controller()->ic_ess))
        fHalService->get80211Controller()->ic_flags |= IEEE80211_F_AUTO_JOIN;
#ifdef AIRPORT_WCL
    if (bsdInterface)
        bsdInterface->registerService();
#endif
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    mtkAwdlAbiDiag(this);
    {
        /* Diagnostic: opt-in test timing peer (amtk_awdl_testpeer=1) so the
         * host NDP layer programs a kernel neighbor for a known MAC and
         * userspace can drive unicast AWDL data TX for HAL validation. */
        int testPeer = 0;
        if (PE_parse_boot_argn("amtk_awdl_testpeer", &testPeer, sizeof(testPeer)) && testPeer) {
            const uint8_t tp[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
            memcpy(awdlTestPeer.address, tp, sizeof(tp));
            snprintf(awdlTestPeer.hostname, sizeof(awdlTestPeer.hostname), "testpeer");
            mtkDiagSetProp(this, "MtkAwdlTestPeer", "02:11:22:33:44:55");
        }
    }
    {
        int no_awdl = 0;
        if (PE_parse_boot_argn("-mtknoawdl", &no_awdl, sizeof(no_awdl))) {
            mtkDiagSetProp(this, "MtkAwdlAutoArmed", false);
            mtkDiagSetProp(this, "MtkAwdlDisableReason", "boot-arg");
        } else if (!mtkAwdlTahoeAbiMatches()) {
            mtkDiagSetProp(this, "MtkAwdlAutoArmed", false);
            mtkDiagSetProp(this, "MtkAwdlDisableReason", "abi-mismatch");
        } else if (!fHalService || !fHalService->awdlEngineReady()) {
            mtkDiagSetProp(this, "MtkAwdlAutoArmed", false);
            mtkDiagSetProp(this, "MtkAwdlDisableReason", "hal-stub");
        } else if (awdlRegistrationLock) {
            IOLockLock(awdlRegistrationLock);
            if (!awdlStopping) {
                __atomic_store_n(&mtk_awdl_diagnostics_armed, 1, __ATOMIC_RELEASE);
                mtkDiagSetProp(this, "MtkAwdlProbeArmed", true);
                mtkDiagSetProp(this, "MtkAwdlAutoArmed", true);
                mtkDiagSetProp(this, "MtkAwdlChipMode", isMT7922() ? "mt7922" : "mt7921");
#ifdef MTK_DIAG
                IOLog("MTK AWDL: auto-armed AWDL for %s\n", isMT7922() ? "MT7922" : "MT7921");
#endif
            }
            IOLockUnlock(awdlRegistrationLock);
            if (!awdlStopping && awdlRxTimer == nullptr && gMtkWorkloop && fHalService) {
                awdlRxTimer = IOTimerEventSource::timerEventSource(this, &AirportMtk7922::awdlRxService);
                if (awdlRxTimer && gMtkWorkloop->addEventSource(awdlRxTimer) == kIOReturnSuccess) {
                    awdlRxTimer->setTimeoutMS(2);
                    mtkDiagSetProp(this, "MtkAwdlRxTimer", true);
                } else {
                    OSSafeReleaseNULL(awdlRxTimer);
                    mtkDiagSetProp(this, "MtkAwdlRxTimer", false);
                }
            }
        }
    }
#endif
    registerService();
    return true;
}

/* XNU calls systemWillShutdown() for every power-plane driver on system
 * shutdown/restart.  Send a clean over-the-air leave (DISASSOC + DEAUTH)
 * while the link is still RUN so the AP/mesh controller removes our STA/key
 * session; otherwise the next boot's first ASSOCs got no EAPOL M1 until the
 * AP cleared its stale entry (8-11 cycles / 40s+). */
void AirportMtk7922::systemWillShutdown(IOOptionBits specifier)
{
    XYLog("%s specifier=0x%x\n", __FUNCTION__, (unsigned)specifier);
    if ((specifier == kIOMessageSystemWillPowerOff ||
         specifier == kIOMessageSystemWillRestart) && fHalService != NULL) {
        fHalService->shutdownLeave();
    }
    super::systemWillShutdown(specifier);
}

void AirportMtk7922::stop(IOService *provider)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);XYLog("%s\n", __PRETTY_FUNCTION__);
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (awdlRegistrationLock) {
        IOLockLock(awdlRegistrationLock);
        awdlStopping = true;
        __atomic_store_n(&mtk_awdl_diagnostics_armed, 0, __ATOMIC_RELEASE);
        IO80211VirtualInterface *interface = fAwdlIf;
        fAwdlIf = nullptr;
        IOLockUnlock(awdlRegistrationLock);
        if (awdlRxTimer) {
            awdlRxTimer->cancelTimeout();
            awdlRxTimer->disable();
            if (gMtkWorkloop)
                gMtkWorkloop->removeEventSource(awdlRxTimer);
            awdlRxTimer->release();
            awdlRxTimer = nullptr;
        }
        if (interface) {
            static_cast<MtkAWDLInterface *>(interface)->stopLLW();
            detachVirtualInterface(interface, true);
            interface->release();
        }
    }
#endif
    if (bsdInterface != NULL)
        disableAdapter(bsdInterface);
    super::stop(provider);
    setLinkStatus(kIONetworkLinkValid);
    fHalService->detach(pciNub);
    ether_ifdetach(ifp);
    if (fNetIf != NULL) {
        detachInterface(fNetIf, true);
        OSSafeReleaseNULL(fNetIf);
    }
    releaseAll();
}

void AirportMtk7922::free()
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    if (fHalService != NULL) {
        fHalService->release();
        fHalService = NULL;
    }
    if (syncFrameTemplate != NULL && syncFrameTemplateLength > 0) {
        IOFree(syncFrameTemplate, syncFrameTemplateLength);
        syncFrameTemplateLength = 0;
        syncFrameTemplate = NULL;
    }
    if (roamProfile != NULL) {
        IOFree(roamProfile, sizeof(struct apple80211_roam_profile_band_data));
        roamProfile = NULL;
    }
    if (btcProfile != NULL) {
        IOFree(btcProfile, sizeof(struct apple80211_btc_profiles_data));
        btcProfile = NULL;
    }
    super::free();
}

bool AirportMtk7922::createWorkQueue()
{
    XYLog("%s %d\n", __FUNCTION__, gMtkWorkloop != 0);
    return gMtkWorkloop != 0;
}

#ifdef AIRPORT_WCL
IOWorkLoop *AirportMtk7922::getWorkLoop() const
{
    return gMtkWorkloop;
}

IO80211WorkQueue *AirportMtk7922::getWorkQueue() const
#else
IO80211WorkQueue *AirportMtk7922::getWorkQueue()
#endif
{
    return gMtkWorkloop;
}

#ifdef AIRPORT_WCL
CommonFaultReporter *AirportMtk7922::getFaultReporterFromDriver()
#else
void *AirportMtk7922::getFaultReporterFromDriver()
#endif
{
    return driverFaultReporter;
}

IOReturn AirportMtk7922::enable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    super::enable(netif);
    gMtkCommandGate->enable();
    if (power_state)
        enableAdapter(bsdInterface);
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::disable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    super::disable(netif);
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

bool AirportMtk7922::configureInterface(IONetworkInterface *netif)
{
    IONetworkData *nd;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    
    if (super::configureInterface(netif) == false) {
        MTK_ERR("super failed\n");
        return false;
    }
    
    nd = netif->getParameter(kIONetworkStatsKey);
    if (!nd || !(fpNetStats = (IONetworkStats *)nd->getBuffer())) {
        XYLog("network statistics buffer unavailable?\n");
        return false;
    }
    ifp->netStat = fpNetStats;
    ether_ifattach(ifp, OSDynamicCast(IOEthernetInterface, netif));
    fpNetStats->collisions = 0;
#ifdef __PRIVATE_SPI__
#ifdef AIRPORT_WCL
    if (netif->configureOutputPullModel(fHalService->getDriverInfo()->getTxQueueSize(),
        kIONetworkWorkLoopSynchronous, 0,
        IOEthernetInterface::kOutputPacketSchedulingModelNormal, 0) != kIOReturnSuccess)
        return false;
#else
    netif->configureOutputPullModel(fHalService->getDriverInfo()->getTxQueueSize(), 0, 0, IOEthernetInterface::kOutputPacketSchedulingModelNormal, 0);
#endif
#endif
    
    return true;
}

IONetworkInterface *AirportMtk7922::createInterface()
{
    AirportMtk7922EthernetInterface *netif = new AirportMtk7922EthernetInterface;
    if (!netif)
        return NULL;
    if (!netif->initWithSkywalkInterfaceAndProvider(this, fNetIf)) {
        netif->release();
        return NULL;
    }
    return netif;
}

bool AirportMtk7922::createMediumTables(const IONetworkMedium **primary)
{
    IONetworkMedium    *medium;

    OSDictionary *mediumDict = OSDictionary::withCapacity(2);
    if (mediumDict == NULL) {
        XYLog("Cannot allocate OSDictionary\n");
        return false;
    }
    
    medium = IONetworkMedium::medium(kIOMediumIEEE80211, 54000000);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();
    if (primary) {
        *primary = medium;
    }
    medium = IONetworkMedium::medium(kIOMediumIEEE80211None, 0);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();
    
    bool result = publishMediumDictionary(mediumDict);
    if (!result) {
        XYLog("Cannot publish medium dictionary!\n");
    }

    mediumDict->release();
    return result;
}

IOReturn AirportMtk7922::selectMedium(const IONetworkMedium *medium) {
    setSelectedMedium(medium);
    return kIOReturnSuccess;
}

bool AirportMtk7922::
setLinkStatus(UInt32 status, const IONetworkMedium * activeMedium, UInt64 speed, OSData * data)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    struct _ifnet *ifq = &ic->ic_ac.ac_if;
    if (status == currentStatus) {
        return true;
    }
    bool up = (status & kIONetworkLinkActive) != 0;
    if (up && fGuardLinkDown) {
        /* Fast re-auth recovered before the guard expired: hide the brief
         * RUN→AUTH→ASSOC→RUN flap from IO80211/airportd, otherwise airportd
         * reacts to the down event by issuing DISASSOCIATE and forcing a
         * full 5s scan right after our ~150ms re-association. */
        fGuardLinkDown = false;
        bool ret0 = super::setLinkStatus(status, activeMedium, speed, data);
        currentStatus = status;
        return ret0;
    }
    if (!up && !(status & kIONetworkLinkNoNetworkChange) && fNetIf != NULL &&
        ic->ic_opmode == IEEE80211_M_STA && ic->ic_deauth_reason == 34) {
        /* AP reason-34 deauth while associated: guard the link-down
         * notification for 800ms.  rxPollAction() reports the down only if
         * the link has not recovered by then. */
        fGuardLinkDown = true;
        fGuardLinkDownTick = mach_absolute_time();
        fGuardedReason = ic->ic_deauth_reason;
        bool ret0 = super::setLinkStatus(status, activeMedium, speed, data);
        currentStatus = status;
        return ret0;
    }
    bool ret = super::setLinkStatus(status, activeMedium, speed, data);
    currentStatus = status;
    if (fNetIf) {
        if (status & kIONetworkLinkActive) {
#ifdef __PRIVATE_SPI__
            bsdInterface->startOutputThread();
#endif
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkUp, (void *)0);
//            fNetIf->setLinkQualityMetric(100);
        } else if (!(status & kIONetworkLinkNoNetworkChange)) {
#ifdef __PRIVATE_SPI__
            bsdInterface->stopOutputThread();
            bsdInterface->flushOutputQueue();
#endif
            ifq_flush(&ifq->if_snd);
            mq_purge(&ic->ic_mgtq);
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkDown, (void *)ic->ic_deauth_reason);
        }
    }
    return ret;
}

IOReturn AirportMtk7922::
setLinkStateGated(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    AirportMtk7922 *that = OSDynamicCast(AirportMtk7922, target);
#ifdef AIRPORT_WCL
    that->bsdInterface->setLinkState((IO80211LinkState)(uint64_t)arg0);
    static_cast<AirportMtk7922SkywalkInterface *>(that->fNetIf)->handleWCLLink(
        (IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp);
    return kIOReturnSuccess;
#else
    IOReturn ret = that->fNetIf->setLinkState((IO80211LinkState)(uint64_t)arg0, (unsigned int)(uint64_t)arg1);
    that->fNetIf->setRunningState((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp);
    that->fNetIf->postMessage(APPLE80211_M_LINK_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_BSSID_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_SSID_CHANGED, NULL, 0, false);
    if ((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp) {
        that->fNetIf->reportLinkStatus(3, 0x80);
    } else {
        that->fNetIf->reportLinkStatus(1, 0);
    }
    that->bsdInterface->setLinkState((IO80211LinkState)(uint64_t)arg0);
    return ret;
#endif
}

#ifdef __PRIVATE_SPI__
IOReturn AirportMtk7922::outputStart(IONetworkInterface *interface, IOOptionBits options)
{
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    mbuf_t m = NULL;
#ifdef AIRPORT_WCL
    if (!ifp->if_snd.queue)
        return kIOReturnNoResources;
    if (!ifq_empty(&ifp->if_snd))
        (*ifp->if_start)(ifp);
    const uint32_t capacity = ifp->if_snd.queue->getCapacity();
    const uint32_t queued = ifq_len(&ifp->if_snd);
    if (ifq_is_oactive(&ifp->if_snd) || queued >= capacity)
        return kIOReturnNoResources;
    const uint32_t count = MIN(32U, capacity - queued);
    if (interface->dequeueOutputPackets(count, &m) != kIOReturnSuccess || !m)
        return kIOReturnSuccess;
    while (m) {
        mbuf_t next = mbuf_nextpkt(m);
        mbuf_setnextpkt(m, NULL);
        enqueuePacket(m);
        m = next;
    }
    (*ifp->if_start)(ifp);
    if (ifq_is_oactive(&ifp->if_snd))
        return kIOReturnNoResources;
    return kIOReturnSuccess;
#else
    if (ifq_is_oactive(&ifp->if_snd))
        return kIOReturnNoResources;
    while (kIOReturnSuccess == interface->dequeueOutputPackets(1, &m)) {
        if (outputPacket(m, NULL)!= kIOReturnOutputSuccess ||
            ifq_is_oactive(&ifp->if_snd))
            return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
#endif
}

IOReturn AirportMtk7922::networkInterfaceNotification(
                    IONetworkInterface * interface,
                    uint32_t              type,
                    void *                  argument )
{
    XYLog("%s\n", __FUNCTION__);
    return kIOReturnSuccess;
}
#endif

extern const char* hexdump(uint8_t *buf, size_t len);

#ifdef AIRPORT_WCL
UInt32 AirportMtk7922::outputPacket(mbuf_t m, void *param)
{
    IOReturn status = gMtkCommandGate ? gMtkCommandGate->runAction(outputPacketGated, m) : kIOReturnNotReady;
    if (status != kIOReturnOutputSuccess && status != kIOReturnOutputDropped) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    return status;
}

IOReturn AirportMtk7922::outputPacketGated(OSObject *owner, void *arg0, void *, void *, void *)
{
    auto self = static_cast<AirportMtk7922 *>(owner);
    UInt32 status = self->enqueuePacket(static_cast<mbuf_t>(arg0));
    auto ifp = &self->fHalService->get80211Controller()->ic_ac.ac_if;
    if (ifp->if_snd.queue)
        (*ifp->if_start)(ifp);
    return status;
}

UInt32 AirportMtk7922::enqueuePacket(mbuf_t m)
{
    auto ic = fHalService->get80211Controller();
    auto ifp = &ic->ic_ac.ac_if;
    if (ic->ic_state == IEEE80211_S_RUN && ifp->if_snd.queue &&
        m && mbuf_type(m) != MBUF_TYPE_FREE && (mbuf_flags(m) & MBUF_PKTHDR) &&
        ifp->if_snd.queue->lockEnqueue(m))
        return kIOReturnOutputSuccess;
    if (ifp->netStat)
        ++ifp->netStat->outputErrors;
    if (m && mbuf_type(m) != MBUF_TYPE_FREE)
        freePacket(m);
    return kIOReturnOutputDropped;
}
#else
UInt32 AirportMtk7922::outputPacket(mbuf_t m, void *param)
{
//    XYLog("%s\n", __FUNCTION__);
    IOReturn ret = kIOReturnOutputSuccess;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    
    if (fHalService->get80211Controller()->ic_state != IEEE80211_S_RUN || ifp->if_snd.queue == NULL) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    if (m == NULL) {
        XYLog("%s m==NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    if (!(mbuf_flags(m) & MBUF_PKTHDR) ){
        XYLog("%s pkthdr is NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    if (mbuf_type(m) == MBUF_TYPE_FREE) {
        XYLog("%s mbuf is FREE!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    size_t len = mbuf_len(m);
    ether_header_t *eh = (ether_header_t *)mbuf_data(m);
    if (len >= sizeof(ether_header_t) && eh->ether_type == htons(ETHERTYPE_PAE)) { // EAPOL packet
        const char* dump = hexdump((uint8_t*)mbuf_data(m), len);
        XYLog("output EAPOL packet, len: %zu, data: %s\n", len, dump ? dump : "Failed to allocate memory");
        if (dump)
            IOFree((void*)dump, 3 * len + 1);
    }
    if (!ifp->if_snd.queue->lockEnqueue(m)) {
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    (*ifp->if_start)(ifp);
    return ret;
}
#endif

const OSString * AirportMtk7922::newVendorString() const
{
    return OSString::withCString("Apple");
}

const OSString * AirportMtk7922::newModelString() const
{
    return OSString::withCString(fHalService->getDriverInfo()->getFirmwareName());
}

IOReturn AirportMtk7922::getHardwareAddress(IOEthernetAddress *addrP)
{
    if (IEEE80211_ADDR_EQ(etheranyaddr, fHalService->get80211Controller()->ic_myaddr))
        return kIOReturnError;
    else {
        IEEE80211_ADDR_COPY(addrP, fHalService->get80211Controller()->ic_myaddr);
        return kIOReturnSuccess;
    }
}

IOReturn AirportMtk7922::setHardwareAddress(const void *addrP, UInt32 addrBytes)
{
    if (!fNetIf || !addrP)
        return kIOReturnError;
#ifdef AIRPORT_WCL
    const UInt8 *address = static_cast<const UInt8 *>(addrP);
    auto ic = fHalService->get80211Controller();
    bool initializing = (ic->ic_if.if_flags & IFF_UP) && !(ic->ic_if.if_flags & IFF_RUNNING);
    auto update = AirportWCL::planMacUpdate(ic->ic_myaddr, address, addrBytes, initializing);
    if (update == AirportWCL::MacUpdate::Invalid)
        return kIOReturnBadArgument;
    if (update == AirportWCL::MacUpdate::Busy)
        return kIOReturnBusy;
    if (!bsdInterface || !bsdInterface->getIfnet())
        return kIOReturnNotReady;
    errno_t error = ifnet_set_lladdr(bsdInterface->getIfnet(), address, addrBytes);
    if (error)
        return kIOReturnError;
    bsdInterface->setProperty(kIOMACAddress, const_cast<UInt8 *>(address), addrBytes);
    if (update == AirportWCL::MacUpdate::Unchanged)
        return kIOReturnSuccess;
#endif
    if_setlladdr(&fHalService->get80211Controller()->ic_ac.ac_if, (const UInt8 *)addrP);
#ifdef AIRPORT_WCL
    if (ic->ic_if.if_flags & IFF_RUNNING) {
        ic->ic_wcl_mac_reconfig = true;
#else
    if (fHalService->get80211Controller()->ic_state > IEEE80211_S_INIT) {
#endif
        fHalService->disable(bsdInterface);
#ifdef AIRPORT_WCL
        IOReturn ret = fHalService->enable(bsdInterface);
        if (ret != kIOReturnSuccess) {
            ic->ic_wcl_mac_reconfig = false;
            fHalService->disable(bsdInterface);
            return ret;
        }
#else
        fHalService->enable(bsdInterface);
#endif
    }
    return kIOReturnSuccess;
}

#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
IOReturn AirportMtk7922::transmitAwdlAnnouncement(const uint8_t *bytes, size_t length,
                                                  MtkAwdl::TxKind kind, uint8_t channel, bool doorbell)
{
    if (!fHalService)
        return kIOReturnNotReady;
    return fHalService->transmitAwdlAnnouncement(bytes, length, kind, channel, doorbell);
}

void AirportMtk7922::flushAwdlData()
{
    if (fHalService)
        fHalService->flushAwdlData();
}

IOReturn AirportMtk7922::setAwdlMacAddress(const uint8_t *mac, bool enable)
{
    if (!fHalService)
        return kIOReturnNotReady;
    return fHalService->setAwdlMacAddress(mac, enable);
}

uint8_t AirportMtk7922::getAwdlChannel(bool &allowed, uint8_t *visitHome, uint8_t *windowChannel)
{
    allowed = false;
    return fHalService ? fHalService->getAwdlChannel(allowed, visitHome, windowChannel) : 0;
}

void AirportMtk7922::serviceAwdlSlots(const uint8_t *slots, const MtkAwdl::VisitIntent *intent)
{
    if (fHalService)
        fHalService->serviceAwdlSlots(slots, intent);
}

bool AirportMtk7922::readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &counts)
{
    return fHalService && fHalService->readAwdlAnnouncementCompletions(counts);
}

int AirportMtk7922::awdlRxServiceWork()
{
    if (!fHalService || awdlStopping)
        return 0;
    return fHalService->serviceAwdlRx();
}

// Called from the RX watchdog thread right after an AWDL frame is queued.
// Deliver immediately on the shared IO80211 workloop instead of waiting for
// the 2 ms fallback timer: AWDL window tracking needs sub-millisecond RX
// timestamps, and a 2 ms polling lag shifted every transmitted MIF far
// outside the peer's availability window.
void mtkAwdlRxKick(IOEthernetController *owner)
{
    if (!owner || !gMtkWorkloop)
        return;
    gMtkWorkloop->runAction([](OSObject *obj, void *, void *, void *, void *) -> IOReturn {
        auto *self = OSDynamicCast(AirportMtk7922, obj);
        if (self)
            (void)self->awdlRxServiceWork();
        return kIOReturnSuccess;
    }, owner, nullptr, nullptr, nullptr, nullptr);
}

void AirportMtk7922::observeAwdlAction(mbuf_t packet, uint32_t channel, int32_t rssi)
{
    if (!awdlRegistrationLock || !IOLockTryLock(awdlRegistrationLock))
        return;
    if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->observeAction(this, packet, channel, rssi);
    IOLockUnlock(awdlRegistrationLock);
}

void AirportMtk7922::observeAwdlData(mbuf_t packet, uint32_t channel, bool batch, uint64_t rxTimeUS)
{
    if (!gMtkWorkloop || !gMtkWorkloop->inGate() || !awdlRegistrationLock ||
        !IOLockTryLock(awdlRegistrationLock))
        return;
    if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->observeData(packet, channel, batch, rxTimeUS);
    IOLockUnlock(awdlRegistrationLock);
}

void AirportMtk7922::flushAwdlRx()
{
    if (!gMtkWorkloop || !gMtkWorkloop->inGate() || !awdlRegistrationLock ||
        !IOLockTryLock(awdlRegistrationLock))
        return;
    if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->flushRxBatch();
    IOLockUnlock(awdlRegistrationLock);
}

void AirportMtk7922::awdlChannelChanged()
{
    if (!awdlRegistrationLock || !IOLockTryLock(awdlRegistrationLock))
        return;
    if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive())
        static_cast<MtkAWDLInterface *>(fAwdlIf)->radioChanged(this);
    IOLockUnlock(awdlRegistrationLock);
}

void AirportMtk7922::awdlTxCompleted()
{
    if (!gMtkWorkloop || !gMtkWorkloop->inGate() || !awdlRegistrationLock)
        return;
    MtkAWDLInterface *awdl = nullptr;
    if (IOLockTryLock(awdlRegistrationLock)) {
        if (!awdlStopping && fAwdlIf && !fAwdlIf->isInactive()) {
            awdl = static_cast<MtkAWDLInterface *>(fAwdlIf);
            awdl->retain();
        }
        IOLockUnlock(awdlRegistrationLock);
    }
    if (awdl) {
        awdl->onTxCompleted(this);
        awdl->release();
    }
}

void mtkAwdlObserveAction(IOEthernetController *owner, mbuf_t packet, uint32_t channel, int32_t rssi)
{
    if (auto *controller = OSDynamicCast(AirportMtk7922, owner))
        controller->observeAwdlAction(packet, channel, rssi);
}

void mtkAwdlObserveData(IOEthernetController *owner, mbuf_t packet, uint32_t channel, bool batch, uint64_t rxTimeUS)
{
    if (auto *controller = OSDynamicCast(AirportMtk7922, owner))
        controller->observeAwdlData(packet, channel, batch, rxTimeUS);
}

void mtkAwdlFlushRx(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportMtk7922, owner))
        controller->flushAwdlRx();
}

void mtkAwdlChannelChanged(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportMtk7922, owner))
        controller->awdlChannelChanged();
}

void mtkAwdlTxCompleted(IOEthernetController *owner)
{
    if (auto *controller = OSDynamicCast(AirportMtk7922, owner))
        controller->awdlTxCompleted();
}

bool AirportMtk7922::isMT7922()
{
    return fHalService && fHalService->isMT7922();
}

void AirportMtk7922::awdlRxService(OSObject *owner, IOTimerEventSource *sender)
{
    auto *self = OSDynamicCast(AirportMtk7922, owner);
    if (!self || self->awdlStopping || !self->fHalService)
        return;
    const int work = self->fHalService->serviceAwdlRx();
    if (sender && self->awdlRxTimer && !self->awdlStopping)
        sender->setTimeoutMS(work >= 64 ? 1 : 2);
}

SInt32 AirportMtk7922::enableVirtualInterface(IO80211VirtualInterface *vif)
{
    XYLog("%s: vif=%p\n", __FUNCTION__, vif);
    if (vif == fAwdlIf)
        fAwdlEnabled = true;
    return super::enableVirtualInterface(vif);
}

SInt32 AirportMtk7922::disableVirtualInterface(IO80211VirtualInterface *vif)
{
    XYLog("%s: vif=%p\n", __FUNCTION__, vif);
    if (vif == fAwdlIf)
        fAwdlEnabled = false;
    return super::disableVirtualInterface(vif);
}

IO80211VirtualInterface *AirportMtk7922::createVirtualInterface(ether_addr *address, UInt role)
{
    if (mtk_awdl_diagnostics_enabled() && role == APPLE80211_VIF_AWDL && address) {
        mtkDiagSetProp(this, "MtkAwdlProbeFactoryRequested", true);
        mtkDiagSetProp(this, "MtkAwdlStage", "allocating-interface");
        auto *interface = new MtkAWDLInterface;
        if (!interface)
            return nullptr;
        mtkDiagSetProp(this, "MtkAwdlStage", "initializing-interface");
        const auto *ic = fHalService ? fHalService->get80211Controller() : nullptr;
        if (ic && interface->prepareConfiguration(*ic, awdlTestPeer) &&
            interface->init(this, address, role, "awdl"))
            return interface;
        interface->release();
    }
    return nullptr;
}

IOReturn AirportMtk7922::registerAwdlInterface(const ether_addr &requestedAddress)
{
    if (!mtk_awdl_diagnostics_enabled() || !awdlRegistrationLock)
        return kIOReturnNotReady;
    if (!IOLockTryLock(awdlRegistrationLock))
        return kIOReturnBusy;
    IOReturn result = kIOReturnNotReady;
    if (fAwdlIf) {
        result = kIOReturnSuccess;
    } else {
        ether_addr address = requestedAddress;
        mtkDiagSetProp(this, "MtkAwdlStage", "attaching-interface");
        IO80211VirtualInterface *interface = nullptr;
        result = kIOReturnError;
        if (attachVirtualInterface(&interface, &address, APPLE80211_VIF_AWDL, false) && interface) {
            result = static_cast<MtkAWDLInterface *>(interface)->initializeNetwork(this, gMtkWorkloop, address);
            if (result == kIOReturnSuccess)
                fAwdlIf = interface;
            else {
                interface->detach(this);
                interface->release();
            }
        }
    }
    mtkDiagSetProp(this, "MtkAwdlCreateResult", static_cast<UInt32>(result), 32);
#ifdef MTK_DIAG
    IOLog("MTK AWDL: create result 0x%x\n", static_cast<UInt32>(result));
#endif
    IOLockUnlock(awdlRegistrationLock);
    return result;
}
#endif

UInt32 AirportMtk7922::getFeatures() const
{
    return fHalService->getDriverInfo()->supportedFeatures();
}

IOReturn AirportMtk7922::setPromiscuousMode(IOEnetPromiscuousMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::setMulticastMode(IOEnetMulticastMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::setMulticastList(IOEthernetAddress* addr, UInt32 len)
{
    return fHalService->getDriverController()->setMulticastList(addr, len);
}

IOReturn AirportMtk7922::getPacketFilters(const OSSymbol *group, UInt32 *filters) const
{
    IOReturn    rtn = kIOReturnSuccess;
    if (group == gIOEthernetWakeOnLANFilterGroup && magicPacketSupported)
        *filters = kIOEthernetWakeOnMagicPacket;
    else if (group == gIONetworkFilterGroup)
        *filters = kIOPacketFilterMulticast | kIOPacketFilterPromiscuous;
    else
        rtn = IOEthernetController::getPacketFilters(group, filters);
    return rtn;
}

SInt32 AirportMtk7922::
enableFeature(IO80211FeatureCode code, void *data)
{
    if (code == kIO80211Feature80211n) {
        return 0;
    }
    return 102;
}

bool AirportMtk7922::getLogPipes(CCPipe**logPipe, CCPipe**eventPipe, CCPipe**snapshotsPipe)
{
    bool ret = false;
    if (logPipe) {
        *logPipe = driverLogPipe;
        ret = true;
    }
    if (eventPipe) {
        *eventPipe = driverDataPathPipe;
        ret = true;
    }
    if (snapshotsPipe) {
        *snapshotsPipe = driverSnapshotsPipe;
        ret = true;
    }
    return ret;
}

#define APPLE80211_CAPA_AWDL_FEATURE_AUTO_UNLOCK    0x00000004
#define APPLE80211_CAPA_AWDL_FEATURE_WOW            0x00000080

IOReturn AirportMtk7922::
getCARD_CAPABILITIES(OSObject *object,
                                     struct apple80211_capability_data *cd)
{
    uint32_t caps = fHalService->get80211Controller()->ic_caps;
    memset(cd, 0, sizeof(struct apple80211_capability_data));
    
    if (caps & IEEE80211_C_WEP)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_WEP;
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_TKIP | 1 << APPLE80211_CAP_AES_CCM;
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_PMGT)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_PMGT;
    // if (caps & IEEE80211_C_IBSS)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_IBSS;
    // if (caps & IEEE80211_C_HOSTAP)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_HOSTAP;
    // AES not enabled, like on Apple cards
    
    if (caps & IEEE80211_C_SHSLOT)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHSLOT - 8);
    if (caps & IEEE80211_C_SHPREAMBLE)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHPREAMBLE - 8);
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_WPA1 - 8) | 1 << (APPLE80211_CAP_WPA2 - 8) | 1 << (APPLE80211_CAP_TKIPMIC - 8);
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_TXPMGT)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_TXPMGT - 8);
    // if (caps & IEEE80211_C_MONITOR)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_MONITOR - 8);
    // WPA not enabled, like on Apple cards

    cd->version = APPLE80211_VERSION;
    cd->capabilities[2] = 0xFF; // BURST, WME, SHORT_GI_40MHZ, SHORT_GI_20MHZ, WOW, TSN, ?, ?
    cd->capabilities[3] = 0x2B;
    cd->capabilities[5] = 0x40;
    cd->capabilities[6] = (
//                           1 |    //MFP capable
                           0x8 |
                           0x4 |
                           0x80
                           );
    *(uint16_t *)&cd->capabilities[8] = 0x201;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (mtk_awdl_diagnostics_enabled()) {
        cd->capabilities[4] |= (1 << 0);
        cd->capabilities[9] |= (1 << 0);
        mtkDiagSetProp(this, "MtkAwdlProbeArmedCapsRead", true);
    }
#endif
//
//    cd->capabilities[2] |= 0x10;
//    cd->capabilities[5] |= 0x1;
//
//    cd->capabilities[2] |= 0x2;
//
//    cd->capabilities[3] |= 0x20;
//
//    cd->capabilities[0] |= 0x80;
//
//    cd->capabilities[3] |= 0x80;
//    cd->capabilities[4] |= 0x4;
//
//    cd->capabilities[4] |= 0x1;
//    cd->capabilities[3] |= 0x1;
//    cd->capabilities[6] |= 0x8;
//
//    cd->capabilities[3] |= 3;
//    cd->capabilities[4] |= 2;
//    cd->capabilities[6] |= 0x10;
//    cd->capabilities[5] |= 0x20;
//    cd->capabilities[5] |= 0x80;
//
//    if (cd->capabilities[6] & 0x20) {
//        cd->capabilities[2] |= 8;
//    }
//    cd->capabilities[5] |= 8;
//    cd->capabilities[8] |= 2;
//
//    cd->capabilities[11] |= (2 | 4 | 8 | 0x10 | 0x20 | 0x40 | 0x80);
    
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
getDRIVER_VERSION(OSObject *object,
                                  struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    snprintf(hv->string, sizeof(hv->string), "AirportMtk7922: %s%s fw: %s", AIRPORT_MTK7922_VERSION, GIT_COMMIT, fHalService->getDriverInfo()->getFirmwareVersion());
    hv->string_len = strlen(hv->string);
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
getHARDWARE_VERSION(OSObject *object,
                                    struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    strncpy(hv->string, fHalService->getDriverInfo()->getFirmwareVersion(), sizeof(hv->string));
    hv->string_len = strlen(fHalService->getDriverInfo()->getFirmwareVersion());
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
getCOUNTRY_CODE(OSObject *object,
                                struct apple80211_country_code_data *cd)
{
    char user_override_cc[3];
    const char *cc_fw = fHalService->getDriverInfo()->getFirmwareCountryCode();
    bool fw_unknown;
    const char *cc;

    if (!cd)
        return kIOReturnError;
    cd->version = APPLE80211_VERSION;
    memset(user_override_cc, 0, sizeof(user_override_cc));
    PE_parse_boot_argn("mtk7922_cc", user_override_cc, 3);
    /* P8: HAL now reports the AP 802.11d Country IE when learned; "00"/"ZZ"
     * still mean unknown and fall back to geo_location_cc. */
    fw_unknown = cc_fw == NULL || cc_fw[0] == '\0' ||
                 (cc_fw[0] == '0' && cc_fw[1] == '0') ||
                 (cc_fw[0] == 'Z' && cc_fw[1] == 'Z');
    /* user_override_cc > firmware/AP cc > geo_location_cc */
    if (user_override_cc[0])
        cc = user_override_cc;
    else if (!fw_unknown)
        cc = cc_fw;
    else if (geo_location_cc[0])
        cc = geo_location_cc;
    else
        cc = cc_fw;
    strncpy((char*)cd->cc, cc, sizeof(cd->cc));
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
setCOUNTRY_CODE(OSObject *object, struct apple80211_country_code_data *data)
{
    XYLog("%s cc=%s\n", __FUNCTION__, data->cc);
    if (data && data->cc[0] != 120 && data->cc[0] != 88) {
        memcpy(geo_location_cc, data->cc, sizeof(geo_location_cc));
        if (fHalService != NULL)
            fHalService->setCountryCode((const char *)geo_location_cc);
        fNetIf->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
    }
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
getPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
    if (!pd)
        return kIOReturnError;
    pd->version = APPLE80211_VERSION;
    pd->num_radios = 4;
    pd->power_state[0] = power_state;
    pd->power_state[1] = power_state;
    pd->power_state[2] = power_state;
    pd->power_state[3] = power_state;
    return kIOReturnSuccess;
}

IOReturn AirportMtk7922::
setPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
    if (!pd)
        return kIOReturnError;
#ifdef MTK_DIAG
    IOLog("AirportMtk7922: setPOWER: num_radios[%d]  power_state(0:%u  1:%u  2:%u  3:%u)\n", pd->num_radios, pd->power_state[0], pd->power_state[1], pd->power_state[2], pd->power_state[3]);
#endif
    if (pd->num_radios > 0) {
        bool isRunning = (fHalService->get80211Controller()->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING)) != 0;
        if (pd->power_state[0] == 0) {
#ifdef AIRPORT_WCL
            fHalService->get80211Controller()->ic_wcl_mac_reconfig = false;
#endif
            changePowerStateToPriv(kPowerStateOff);
            if (isRunning) {
                net80211_ifstats(fHalService->get80211Controller());
                disableAdapter(bsdInterface);
            }
        } else {
            changePowerStateToPriv(kPowerStateOn);
            if (!isRunning)
                enableAdapter(bsdInterface);
        }
        power_state = (pd->power_state[0]);
    }
    
    return kIOReturnSuccess;
}

SInt32 AirportMtk7922::apple80211_ioctl(IO80211SkywalkInterface *interface,unsigned long cmd,void *data, bool b1, bool b2)
{
    if (!ml_at_interrupt_context())
        XYLog("%s cmd: %s b1: %d b2: %d\n", __FUNCTION__, convertApple80211IOCTLToString((unsigned int)cmd), b1, b2);
#ifdef AIRPORT_WCL
    return kIOReturnUnsupported;
#else
    return super::apple80211_ioctl(interface, cmd, data, b1, b2);
#endif
}

SInt32 AirportMtk7922::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data)
{
    if (!ml_at_interrupt_context())
        XYLog("%s 1 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return kIOReturnUnsupported;
}

SInt32 AirportMtk7922::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data,void *)
{
    if (!ml_at_interrupt_context())
        XYLog("%s 2 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return kIOReturnUnsupported;
}

IOReturn AirportMtk7922::enableAdapter(IONetworkInterface *netif)
{
#ifdef AIRPORT_WCL
    IOReturn status = fHalService->enable(netif);
    if (status != kIOReturnSuccess)
        return status;
#else
    fHalService->enable(netif);
#endif
    watchdogTimer->setTimeoutMS(kWatchDogTimerPeriod);
    watchdogTimer->enable();
    if (rxPollTimer) {
        rxPollTimer->setTimeoutMS(1);
        rxPollTimer->enable();
    }
    /* disableAdapter() disables scanSource; re-enable it on power-on/wake.
     * Without this, WCL scans arm scanSource's 20s/0ms timeout on a disabled
     * timer, so ScanDone never fires and airportd retries SCAN_REQ in a tight
     * busy loop for tens of seconds after a Wi-Fi power toggle/wake
     * (observed 10:43-10:45: NS 1>1 churn + scanErr=30 until autojoin). */
    if (scanSource)
        scanSource->enable();
    return kIOReturnSuccess;
}

void AirportMtk7922::disableAdapter(IONetworkInterface *netif)
{
    /* P5 sleep/wake/power-off: cancel every deferred scan/result timer so
     * nothing can call into IO80211 while the device is powered down or
     * mid power transition (wake crash in IO80211Family postMessage). */
    if (scanSource) {
        scanSource->cancelTimeout();
        scanSource->disable();
    }
    fScanDoneWait = 0;
    fNextNodeToSend = NULL;
    fScanResultWrapping = false;
    if (rxPollTimer) {
        rxPollTimer->cancelTimeout();
        rxPollTimer->disable();
    }
    watchdogTimer->cancelTimeout();
    watchdogTimer->disable();
    fHalService->disable(netif);
}

IOReturn AirportMtk7922::
tsleepHandler(OSObject* owner, void* arg0, void* arg1, void* arg2, void* arg3)
{
    AirportMtk7922* dev = OSDynamicCast(AirportMtk7922, owner);
    if (dev == 0)
        return kIOReturnError;
    
    if (arg1 == 0) {
        if (gMtkCommandGate->commandSleep(arg0, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    } else {
        AbsoluteTime deadline;
        clock_interval_to_deadline((*(int*)arg1), kNanosecondScale, reinterpret_cast<uint64_t*> (&deadline));
        if (gMtkCommandGate->commandSleep(arg0, deadline, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    }
}

bool AirportMtk7922::initPCIPowerManagment(IOPCIDevice *provider)
{
    UInt16 reg16;

    reg16 = provider->configRead16(kIOPCIConfigCommand);

    reg16 |= ( kIOPCICommandBusMaster       |
               kIOPCICommandMemorySpace     |
               kIOPCICommandMemWrInvalidate );

    reg16 &= ~kIOPCICommandIOSpace;  // disable I/O space

    provider->configWrite16( kIOPCIConfigCommand, reg16 );
    provider->findPCICapability(kIOPCIPowerManagementCapability,
                                &pmPCICapPtr);
    if (pmPCICapPtr) {
        UInt16 pciPMCReg = provider->configRead32( pmPCICapPtr ) >> 16;
        if (pciPMCReg & kPCIPMCPMESupportFromD3Cold)
            magicPacketSupported = true;
        provider->configWrite16((pmPCICapPtr + 4), 0x8000 );
        IOSleep(10);
    }
    return true;
}

static IOPMPowerState powerStateArray[kPowerStateCount] =
{
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

void AirportMtk7922::unregistPM()
{
    if (powerOffThreadCall) {
        thread_call_free(powerOffThreadCall);
        powerOffThreadCall = NULL;
    }
    if (powerOnThreadCall) {
        thread_call_free(powerOnThreadCall);
        powerOnThreadCall = NULL;
    }
    if (powerWakeThreadCall) {
        thread_call_free(powerWakeThreadCall);
        powerWakeThreadCall = NULL;
    }
}

IOReturn AirportMtk7922::setPowerState(unsigned long powerStateOrdinal, IOService *policyMaker)
{
    IOReturn result = IOPMAckImplied;
    
    if (pmPowerState == powerStateOrdinal)
        return result;
    switch (powerStateOrdinal) {
        case kPowerStateOff:
            if (powerOffThreadCall) {
                retain();
                if (thread_call_enter(powerOffThreadCall))
                    release();
                result = 5000000;
            }
            break;
        case kPowerStateOn:
            if (powerOnThreadCall) {
                retain();
                if (thread_call_enter(powerOnThreadCall))
                    release();
                result = 5000000;
            }
            break;
            
        default:
            break;
    }
    return result;
}

IOReturn AirportMtk7922::setWakeOnMagicPacket(bool active)
{
    magicPacketEnabled = active;
    return kIOReturnSuccess;
}

static void handleSetPowerStateOff(thread_call_param_t param0,
                             thread_call_param_t param1)
{
    AirportMtk7922 *self = (AirportMtk7922 *)param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOff,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOff();
        self->release();
    }
}

static void handleSetPowerStateOn(thread_call_param_t param0,
                            thread_call_param_t param1)
{
    AirportMtk7922 *self = (AirportMtk7922 *) param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOn,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOn();
        self->release();
    }
}

static void handleWakeReconnect(thread_call_param_t param0,
                                thread_call_param_t param1)
{
    AirportMtk7922 *self = (AirportMtk7922 *)param0;

    if (param1 == 0) {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                          handleWakeReconnect,
                                          (void *)1);
    } else {
        self->wakeReconnect();
        self->release();
    }
}

IOReturn AirportMtk7922::registerWithPolicyMaker(IOService *policyMaker)
{
    IOReturn ret;

    pmPowerState = kPowerStateOn;
    pmPolicyMaker = policyMaker;

    powerOffThreadCall = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOff,
                                            (thread_call_param_t)this);
    powerOnThreadCall  = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOn,
                                              (thread_call_param_t)this);
    powerWakeThreadCall = thread_call_allocate(
                                            (thread_call_func_t)handleWakeReconnect,
                                            (thread_call_param_t)this);
    ret = pmPolicyMaker->registerPowerDriver(this,
                                             powerStateArray,
                                             kPowerStateCount);
    return ret;
}

void AirportMtk7922::setPowerStateOff()
{
    XYLog("%s\n", __FUNCTION__);
    pmPowerState = kPowerStateOff;
    disableAdapter(bsdInterface);
    pmPolicyMaker->acknowledgeSetPowerState();
}

void AirportMtk7922::wakeReconnect()
{
    if (pmPowerState != kPowerStateOn || fHalService == NULL ||
        bsdInterface == NULL)
        return;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    bool isRunning = (ifp->if_flags & (IFF_UP | IFF_RUNNING)) != 0;
    if (!isRunning) {
        XYLog("%s: re-enable adapter after wake\n", __FUNCTION__);
        enableAdapter(bsdInterface);
    }
}

void AirportMtk7922::setPowerStateOn()
{
    XYLog("%s\n", __FUNCTION__);
    pmPowerState = kPowerStateOn;
    /* P5 sleep/wake: acknowledge IOPM first and run the reconnect (full hw
     * scan + auth, several seconds) asynchronously on the command gate so
     * wake handling is not blocked inside setPowerState and no stale
     * scan/event state is posted during the power transition. */
    if (pmPolicyMaker != NULL)
        pmPolicyMaker->acknowledgeSetPowerState();
    if (powerWakeThreadCall != NULL) {
        retain();
        if (thread_call_enter(powerWakeThreadCall))
            release();
    } else {
        wakeReconnect();
    }
}
