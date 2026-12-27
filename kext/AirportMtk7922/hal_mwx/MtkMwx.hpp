/*
 * MtkMwx.hpp — MediaTek MT7922 (14c3:0616) HAL for AirportMtk7922.
 *
 * P1: stub HAL: attach() initialises a hardware-less struct ieee80211com on
 * top of itl80211 and publishes the interface.
 * P2 (in progress): port of OpenBSD mwx(4). B1 = BAR0 map + register access,
 * B3 = MT_CONN_ON_LPCTL pmctrl handshake, then MT_HW_CHIPID / MT_HW_REV.
 * If the hardware probe fails, attach() falls back to the P1 stub behaviour.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef MtkMwx_hpp
#define MtkMwx_hpp

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSMetaClass.h>

#include <HAL/MtkHalService.hpp>
#include <HAL/MtkDriverInfo.hpp>
#include <HAL/MtkDriverController.hpp>
#include <compat.h>
#include "MwxHwType.h"
#include "MwxFwNames.h"
#include "MwxDmaLayout.h"

class IOBufferMemoryDescriptor;
class IODMACommand;

struct ieee80211com;
struct ieee80211_node;
struct ieee80211_key;
struct _ifnet;
struct mbuf_list;

// RSSI offset used by the Apple80211 <-> net80211 conversion in the bridge layer
// (same convention as itlwm's IWM_DBM constants).
#define MTK_MIN_DBM (-100)

class MtkMwx : public MtkHalService, public MtkDriverInfo, public MtkDriverController {
    OSDeclareDefaultStructors(MtkMwx)

public:
    // 匹配 14c3:0616 (MT7922) / 14c3:7922
    static bool mtk_match(IOPCIDevice *device);

    // MtkHalService
    void free() override;
    bool attach(IOPCIDevice *device) override;
    void detach(IOPCIDevice *device) override;
    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    struct ieee80211com *get80211Controller() override;
    /* MTBP pinned BSSID (all-zero = none); used by WCL join override so a
     * diagnostic pin also applies to airportd-initiated joins. */
    void getBssidPin(uint8_t out[6]) const {
        for (int i = 0; i < 6; i++)
            out[i] = fBssidPin[i];
    }
    /* Boot/association timeline ring (published as MtkEvtLog); safe to call
     * from net80211/WCL callbacks as well as the RX poll thread. */
    void noteEvent(const char *fmt, ...);
    void shutdownLeave() override;
    /* Firmware crash recovery worker (runs on a thread_call, not the
     * controller workloop, so WCL lifecycle notifications are safe). */
    void crashRecoveryThread();
    /* Reconnect fast path: when a join targets the BSS we were just
     * associated with (e.g. the AP's 3s DEAUTH r=2 after power toggle),
     * allow the next hw scan to cover only its known channel.  Falls back
     * to a full scan if the target is not found. */
    bool armJoinFastScan(const uint8_t bssid[6]);
    bool armJoinFastScanChannel(const uint8_t bssid[6], uint8_t chan,
                                uint8_t band);
    /* BSSID -> last seen channel cache (survives net80211 INIT/tree clear at
     * boot MAC reconfig); lets the first WCL join fast-scan the requested
     * BSS's channel instead of a full scan. */
    bool lookupKnownBssChan(const uint8_t bssid[6], uint8_t *chan,
                            uint8_t *band) const;
    bool joinFastScanDone() const { return fScanFastDone; }
    uint8_t joinFastScanChan() const {
        return fScanFastDone ? fJoinScanChan : 0;
    }
    /* Start/restart a hardware scan for a new WCL scan request even when
     * net80211 is already in S_SCAN (end_scan single-pass return leaves the
     * state in SCAN without an active scan; otherwise the next WCL scan
     * request would sit until the 20s scanSource timeout). */
    void requestWclScanStart() {
        fScanPending = true;
        if (fScanActive)
            fScanRestartReq = true;
    }
    /* Record AP DEAUTH r=2 time: if airportd re-joins late (>5.5s), allow
     * another targeted fast scan even after the rapid-retry streak cap. */
    /* Wait (bounded) for leave-frame TXS completion + TX DMA consume before
     * state teardown/suspend; logs `MtkLeaveTx`/event for verification. */
    uint32_t txMgmtCount() const { return fTxMgmt; }
    uint32_t txFailCount() const { return fTxFail; }
    uint32_t txsCount() const { return fTxsCount; }
    uint32_t txsErrCount() const { return fTxsErr; }
    void waitLeaveTx(const char *tag, uint32_t maxMs, uint32_t txsBefore,
                     uint32_t mgmtBefore, uint32_t failBefore,
                     uint32_t errBefore);
    void noteDeauthForFastScan(uint32_t reason) {
        if (reason == 2 || reason == 15) {
            uint64_t now = mach_absolute_time();
            fLastDeauthTick = now;
            /* Each AP-initiated DEAUTH r=2 opens a fresh airportd re-join;
             * allow its targeted single-channel fast-scan (0.27s) again
             * instead of falling back to a ~3s full scan after 2 fast tries. */
            fFastScanStreak = 0;
            /* Diagnose the failed RUN window: did the AP send any data
             * (EAPOL retries) to us, or only beacons? */
            noteEvent("DEARUN ms=%llu data=%u prot=%u bcn=%u mgmt=%u ctl=%u notme=%u obss=%u eap=%u",
                      (unsigned long long)(fRunTick ? (now - fRunTick) / 1000000ULL : 0ULL),
                      (unsigned)(fRunDataRx - fRunBaseData),
                      (unsigned)(fRunProtRx - fRunBaseProt),
                      (unsigned)(fRunBeaconRx - fRunBaseBeacon),
                      (unsigned)(fRunMgmtOther - fRunBaseMgmtOther),
                      (unsigned)(fRunCtlRx - fRunBaseCtl),
                      (unsigned)(fRxDropNotMe - fRunBaseNotMe),
                      (unsigned)(fRxDropOtherBss - fRunBaseObss),
                      (unsigned)(fRxEapol - fRunEapolBase));
        }
    }
    /* WCL leaveWCLNetwork() already transmitted RUN->leave DISASSOC+DEAUTH
     * (and at power-off both get TXS 1/1 in ~1ms).  disable() uses this to
     * avoid sending a redundant DEAUTH after the AP already tore us down. */
    void markWclLeave() { fWclLeaveTick = mach_absolute_time(); }
    bool wclLeaveRecent() const {
        return fWclLeaveTick != 0 &&
               (mach_absolute_time() - fWclLeaveTick) < 2000000000ULL;
    }
#ifdef AIRPORT_WCL
    IOReturn setScanHomeAwayTime(uint32_t milliseconds) override {
        if (fIc != NULL)
            fIc->ic_wcl_scan_away_time_ms = milliseconds;
        return kIOReturnSuccess;
    }
#endif
    MtkDriverInfo *getDriverInfo() override;
    MtkDriverController *getDriverController() override;
    bool isMT7922() override;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    bool awdlEngineReady() override;
    IOReturn transmitAwdlAnnouncement(const uint8_t *, size_t, MtkAwdl::TxKind, uint8_t, bool) override;
    void flushAwdlData() override;
    uint8_t getAwdlChannel(bool &allowed, uint8_t *visitHome = nullptr, uint8_t *windowChannel = nullptr) override;
    void serviceAwdlSlots(const uint8_t *, const MtkAwdl::VisitIntent * = nullptr) override;
    bool readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &) override;
    IOReturn setAwdlMacAddress(const uint8_t *, bool) override;
    int serviceAwdlRx() override;
#endif

    // MtkDriverInfo
    const char *getFirmwareVersion() override;
    int16_t getBSSNoise() override;
    bool is5GBandSupport() override;
    int getTxNSS() override;
    const char *getFirmwareName() override;
    UInt32 supportedFeatures() override;
    const char *getFirmwareCountryCode() override;
    uint32_t getTxQueueSize() override;

    // MtkDriverController
    void clearScanningFlags() override;
    IOReturn setMulticastList(IOEthernetAddress *addr, int count) override;

    // P4 TX: if_start callback entry (drains ic_mgtq / if_snd)
    void startTx(struct _ifnet *ifp);

    // P4: periodic RX poll + scan state machine (MtkHalService)
    int pollRx() override;
    void setCountryCode(const char *cc) override;
    int handleNewState(struct ieee80211com *ic, int nstate, int arg);
    int handleAmpduRxStart(struct ieee80211com *ic, struct ieee80211_node *ni,
                           uint8_t tid);
    void handleAmpduRxStop(struct ieee80211com *ic, struct ieee80211_node *ni,
                           uint8_t tid);
    int handleAmpduTxStart(struct ieee80211com *ic, struct ieee80211_node *ni,
                           uint8_t tid);
    void handleAmpduTxStop(struct ieee80211com *ic, struct ieee80211_node *ni,
                           uint8_t tid);
    int handleBgscanStart(struct ieee80211com *ic);
    int bgscanBusy() const;
    int bgscanRecent() const;
    int scanMsgAllowed() const;
    int mcuHwScanChans(struct ieee80211com *ic, const uint8_t *chans,
                       const uint8_t *bands, int n, uint16_t dwell);
    void setBgscanChannels(const uint8_t *chans, const uint8_t *bands, int n);
    int mcuRxBaUpdate(uint8_t tid, bool enable, uint16_t ssn,
                      uint16_t winsize, const uint8_t *peer, bool amsdu);
    int mcuTxBaUpdate(uint8_t tid, bool enable, uint16_t ssn,
                      uint16_t winsize);
    int handleSetKey(struct ieee80211com *ic, struct ieee80211_node *ni,
                     struct ieee80211_key *k);
    void handleDeleteKey(struct ieee80211com *ic, struct ieee80211_node *ni,
                         struct ieee80211_key *k);
    int txRssiDbm() const { return fTxRssiAvg; }
    uint32_t txRateLevel() const { return fTxRateLevel; }

    // P2 hardware state (B1/B3)
    bool hwReady() const { return fHwMapped; }
    uint32_t hwChipId() const { return fChipId; }
    MwxHwType hwType() const { return fHwType; }
    uint32_t hwRev() const { return fHwRev; }

private:
    // P2 hardware bring-up
    bool hwProbe(IOPCIDevice *device);
    void hwTeardown();
    void hwProp(const char *key, const char *val);
    uint32_t regAddr(uint32_t reg);
    uint32_t regRead(uint32_t reg);
    void regWrite(uint32_t reg, uint32_t val);
    uint32_t regRmw(uint32_t reg, uint32_t val, uint32_t mask);
    int regPoll(uint32_t reg, uint32_t val, uint32_t mask, int timeoutMs);
    int mcuFwPmctrl();
    int mcuDrvPmctrl();
    int hwWfsysReset();
    void hwIntMask();
    void hwWfdmaMt7925Extras();
    /* P5 sleep/wake: Linux/OpenBSD MT7921 suspend/resume protocol */
    int hwSuspend();
    int hwResume();
    int hwReinitFull();
    void pciEnsureAttachment();
    int mcuSetHifSuspend(int suspend, int timeoutMs = 3000);

    // P2 B6: DMA descriptor rings + WFDMA0 enable
    struct MwxDmaBuf {
        IOBufferMemoryDescriptor *bmd;
        IODMACommand *cmd;
        void *vaddr;
        uint64_t paddr;
        size_t size;
    };
    struct MwxDmaQueue {
        MwxDmaBuf desc;
        uint32_t regbase;
        uint32_t count;
        uint32_t prod;
        uint32_t cons;
    };
    bool dmaAlloc(MwxDmaBuf *b, size_t size, uint32_t align);
    void dmaFree(MwxDmaBuf *b);
    int dmaQueueAlloc(MwxDmaQueue *q, uint32_t count, uint32_t regbase);
    void dmaQueueReset(MwxDmaQueue *q);
    void dmaQueueFree(MwxDmaQueue *q);
    int mwxDmaInit();
    void mwxDmaTeardown();
    int mwxDmaResume();
    bool rxRefillSimple(MwxDmaQueue *q, MwxDmaBuf *b);
    bool fDmaInited;
    int fSuspended;
    MwxDmaQueue fDmaTx, fDmaTxMcu, fDmaTxFwdl, fDmaRx, fDmaRxMcu, fDmaRxFwdl;

    // P2 B7a: RX buffer fill (mwx_queue_fill)
    bool rxFillQueue(MwxDmaQueue *q, MwxDmaBuf *b);
    bool mwxRxFill();
    bool fRxFilled;
    MwxDmaBuf *fRxSlots;    /* per-descriptor data-ring RX buffers (12 KB) */
    MwxDmaBuf fRxBufMcu, fRxBufFwdl;
    bool rxFillDataQueue();
    void rxDataSlotsFree();
    /* Multi-descriptor RX frame reassembly (large frames / A-MSDU) */
    uint8_t *fRxAsmBuf;
    uint32_t fRxAsmLen, fRxAsmFrags, fRxAsmFrames, fRxAsmDrops;
    uint32_t fRxBigFrames, fRxMaxLen;
    /* A-MSDU debug snapshot (last frame with rxd4 payload_format != 0) */
    uint32_t fAmsduDbgN, fAmsduDbgRxd4, fAmsduDbgRxd2, fAmsduDbgFc;
    uint32_t fAmsduDbgLen, fAmsduDbgHdr;
    uint8_t fAmsduDbgRaw[64];
    /* A-MSDU payload-format / MIC-fail correlation diagnostics */
    uint32_t fAmsduFmt[4];
    uint32_t fAmsduNoQbit, fAmsduErrBit, fAmsduRxd3Bit;
    uint32_t fAmsduLastSeq[4], fAmsduLastLen[4];
    uint32_t fAmsduLastRxd2[4], fAmsduLastRxd1[4];
    uint32_t fAmsduHistSeq[16], fAmsduHistFmt[16], fAmsduHistLen[16];
    uint32_t fAmsduHistIdx;
    /* HW-crypto diagnostics: last protected DATA frame descriptor/head */
    uint32_t fRxProtDbgN, fRxProtDbgOff, fRxProtDbgLen;
    uint32_t fRxProtDbgRxd[6];
    uint8_t fRxProtDbgRaw[48];
    uint32_t fRxProtDbgRawN;
    uint8_t fRxProtDbgFr[64];
    uint32_t fRxProtDbgFrN;

    // P2 B7b: MCU command channel + firmware download (mwx_load_firmware port)
    bool txRingSend(MwxDmaQueue *q, const void *hdr, size_t hdrlen, const void *data, size_t len);
    void txRingReclaim(MwxDmaQueue *q);
    int mcuPollRx();
    int mcuPollRing(MwxDmaQueue *q, MwxDmaBuf *b);
    int mcuSendCmd(uint32_t cmd, const void *data, size_t len);
    int mcuSendCmdNoWait(uint32_t cmd, const void *data, size_t len);
    int mcuWaitResp(uint8_t seq, uint32_t *val, int timeoutMs);
    int mcuSendWait(uint32_t cmd, const void *data, size_t len, uint32_t *val);
    int mcuSemCtrl(bool get);
    int mcuInitDownload(uint32_t addr, uint32_t len, uint32_t mode);
    int mcuSendFirmware(const uint8_t *data, size_t len, size_t maxLen);
    int mcuSendFirmwareMt7925(const uint8_t *data, size_t len, size_t maxLen);
    int mwxLoadFirmwareMt7925(const uint8_t *praw, uint32_t prawlen,
                              const uint8_t *fwraw, uint32_t fwrawlen,
                              char *step, size_t stepSize,
                              char *fwver, size_t fwverSize,
                              char *fwverraw, size_t fwverrawSize,
                              char *fwverdate, size_t fwverdateSize,
                              uint32_t *patchRegionsOut);
    int mcuStartPatch();
    int mcuStartFirmware(uint32_t addr, uint32_t option);
    int mwxLoadFirmware();
    uint8_t fMcuSeq;
    uint8_t fMcuWaitDone[16];
    uint32_t fMcuWaitInt[16];
    int32_t fMcuWaitErr[16];
    uint32_t fMcuWaitCmd[16];
    uint8_t fMcuDbgHdr[12];     /* first drained MCU RX packet's 12-byte mcu_rxd */
    uint32_t fMcuDbgLen;        /* its HW-reported length */
    bool fMcuDbgSet;
    uint8_t fMcuRespBuf[512];   /* last MCU response payload (after 36-byte hdr) */
    uint32_t fMcuRespLen;
    uint8_t fMcuWaitRsp[16][12]; /* per-seq response head (first 12 payload bytes) */
    uint8_t fMcuWaitRspLen[16];
    uint8_t fMcuLastSeq;
    uint8_t fMcuLastRsp[12];
    uint8_t fMcuLastRspLen;

    // P2 B8: efuse/MAC + PHY caps via MCU GET_NIC_CAPAB (mwx nic capability)
    int mcuGetNicCapability();
    // P2 B9: MCU init (fw_log_2_host + set_eeprom)
    int mcuFwLog2Host(uint8_t ctrl);
    int mcuSetEeprom();
    // P3 pre-init: deep sleep / MAC init / channel domain
    int mcuSetDeepSleep(int ena);
    uint32_t readTsfLo(void);
    int mcuSetPsProfile(uint8_t ps_state);
    int mcuSetMacEnable(int band, int enable);
    int mcuSetRtsThreshold(uint32_t len_thresh, uint32_t pkt_thresh);
    void macApplyRtsThresh(const char *where);
    int mcuSetChannelDomain(struct ieee80211com *ic);
    int mcuSetRateTxpower();
    int mcuRateTxpowerBand(int band, const uint8_t *chans, int n_chans, int is_last);
    int hwMacInit();
    int mwx7925PreInit(struct ieee80211com *ic);
    int wtblUpdate(uint32_t idx);
    void macInitBand(uint32_t band);
    void macSetTiming(struct ieee80211_channel *chan);
    void macSetSlot(uint32_t slottime);
    void macResetCounters();
    // P3 pre-init: UNI add_dev + EDCA (set_tx)
    int mcuSendWaitStatus(uint32_t cmd, const void *data, size_t len, uint32_t *status);
    int mcuSendWaitStatusT(uint32_t cmd, const void *data, size_t len, uint32_t *status, int timeoutMs);
    int mcuUniAddDev(bool enable);
    int mcuSetEdca(struct ieee80211com *ic);
    int mcuSetRtsThresh(uint32_t val, uint8_t band);
    /* P5: station BSS info (BSSID/DTIM/beacon interval/QoS) + UNI PS/BCNFT */
    int mcuUpdateBss(struct ieee80211com *ic, struct ieee80211_node *ni);
    int mwx7925BssUpdate(struct ieee80211com *ic, struct ieee80211_node *ni,
                         bool active, bool associated, const char *tag);
    int mcuUniBssPs(uint8_t ps_state);
    int mcuUniBssBcnft(struct ieee80211com *ic, struct ieee80211_node *ni);
    uint32_t fAddDevStatus;
    uint32_t fBssBasicStatus, fBssPsStatus, fBssBcnftStatus;
    uint16_t fBssBcnInt;
    uint8_t fBssDtim;
    uint8_t fBssPhymode;
    // P3 scan: hw scan start/cancel + RX event/frame polling counters
    int mcuHwScan(struct ieee80211com *ic);
    int mcuHwScanCancel();
    int rxPollDataRing();
    uint8_t fScanSeq;
    uint32_t fScanDoneCount;
    uint8_t fScanDoneEid;
    uint32_t fDataRxCount;
    uint32_t fDataRxFrames;
    /* P5 diagnostics / RX ring robustness */
    uint32_t fRxBusErr;
    uint32_t fRxDmaDoneOnly;
    uint32_t fRxDmaDoneSeen;
    uint32_t fRxIdxMismatch;
    uint32_t fLastHostIntSta;
    uint32_t fLastMcuCmd;
    uint32_t fRxRawDmaIdx;
    uint32_t fRxPendingMax;
    uint32_t fRxMoreData;
    uint32_t fRxPsStat;
    uint64_t fTxSubmitTick[128];
    uint64_t fTxLatMax, fTxLatSum;
    uint32_t fTxLatCount;
    uint64_t fLastPollTick, fPollGapMax;
    uint64_t fPollGapLast, fPollGapAvg;
    uint64_t fPollGapMaxS;
    uint32_t fPollGapBig;
    uint32_t fPollGapB1, fPollGapB2, fPollGapB3, fPollGapB4;
    uint16_t fPingTxPid;
    uint32_t fRxRingCalls, fRxNonEmptyCalls, fRxBatchMax, fRxBatchSum;
    uint32_t fRxPendHigh;
    uint64_t fPollDurMax, fPollMcuDurMax, fPollRxDurMax, fIfInputDurMax;
    uint64_t fLastReportTick;
    uint32_t fRxTid[8], fRxTidAmpdu[8];
    uint32_t fRxQosData, fRxNonQosData;
    uint32_t fRxLastCtrl;
    bool fPsReassert;
    uint32_t fPsReassertCount;
    bool fReconnecting;
    /* P5 RX-rate / TX-status diagnostics */
    uint32_t fRxRateV0, fRxRateV1;
    uint32_t fRxRateMode, fRxRateIdx, fRxRateNsts;
    int32_t fRxDataRssi;
    uint32_t fRxDataRateV0;
    /* P7 download diagnostics: RX rate histogram + A-MPDU PPDU aggregation
     * (PPDU boundary detected by changes of the RXD MACTIME timestamp). */
    uint32_t fRxAggPpdu, fRxAggMpdu, fRxAggCur, fRxAggMax;
    uint32_t fRxAggLastTs, fRxAggTsValid;
    uint32_t fRxAggDeltaB[5];   /* inter-PPDU MACTIME delta buckets (us) */
    uint32_t fRxAggSameTs;      /* AMPDU subframes sharing previous timestamp */
    uint32_t fQosAmsduBit;      /* QoS A-MSDU-present bit seen on RX data */
    uint32_t fRxRateVht80_2ss[10], fRxRateVht80_2ssSgi;
    uint32_t fRxRateVhtOther, fRxRateHt, fRxRateLegacy;
    uint32_t fTxsPwr;
    /* P7: TX submit -> TXFREE latency histogram (us buckets) */
    uint32_t fTxLatB[6];
    uint32_t fDataPtype[16], fMcuPtype[16];
    uint32_t fTxsCount, fTxsErr, fTxsAckTo, fTxsRtsTo, fTxsQTo, fTxsBaErr;
    uint32_t fTxsFixed, fTxsBw, fTxsRate, fTxsPid, fTxsWcid;
    uint32_t fTxsTxCnt, fTxsFailCnt, fTxsRetryCnt, fTxsSumTx, fTxsSumRetry;
    uint32_t fTxFreePkts, fTxFreeMsdu, fTxFreeDrop, fTxFreeRetry;
    uint8_t fTxFreeRaw[40];
    uint32_t fTxFreeRawLen;
    void mtkParseTxs(const uint8_t *buf, uint32_t plen);
    void mtkParseTxFree(const uint8_t *buf, uint32_t plen);
    void pollIrqAck();
    uint8_t fScanDoneHdr[64];
    uint32_t fScanDoneLen;
    uint32_t fMcuEvCount;
    uint32_t fMcuCoredump;
    uint32_t fMcuWanFrames;
    uint32_t fMcuOtherPkts;
    uint16_t fEidHist[256];
    uint16_t fExtHist[256];
    uint8_t fEid0Buf[128];
    uint32_t fEid0Len;
    uint32_t fEid0Count;
    uint32_t fEid0Ring;
    // P3 RX: 802.11 frame parsing (NORMAL / NORMAL_MCU packets, any ring)
    void rxParseFrame(const uint8_t *buf, uint32_t plen, uint32_t ring, struct mbuf_list *batch);
    uint32_t fRxFrames;
    uint32_t fRxBeacons;
    uint32_t fRxProbeResp;
    uint32_t fRxOtherKinds;
    uint32_t fRxFrameOff;
    uint32_t fRxFrameLen;
    uint32_t fRxFrameChfreq;
    int32_t fRxFrameRssi;
    uint32_t fRxRxd[6];
    uint8_t fRxFrame[96];
    char fRxSsid[33];
    // P3 scan: net80211 injection + scan test
    int mwxScanTest(struct ieee80211com *ic, bool leaveScan);
    void rxInjectNet80211(const uint8_t *fr, uint32_t flen, uint8_t chan, int rssi_dbm, bool hwdec, struct mbuf_list *batch);
    bool fScanReady;
    bool fInjectRx;
    uint32_t fRxInjected;
    uint32_t fRxInjectFail;
    uint32_t fScanRuns;
    // P4 TX: mgmt/data TX on data ring + channel switch + STA_REC_UPDATE
    int mwxTxFrame(struct ieee80211com *ic, mbuf_t m, struct ieee80211_node *ni);
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    int mwxAwdlTxRaw(const uint8_t *bytes, size_t length, bool doorbell);
    bool rxAwdlDispatch(const uint8_t *fr, uint32_t flen, uint8_t chan, int32_t rssi_dbm);
    bool awdlRxEnqueue(mbuf_t packet, uint8_t chan, int32_t rssi, uint8_t action);
    int awdlPeerSendBss(const uint8_t *mac, uint8_t channel, bool enable);
    int awdlPeerSendRlm(uint8_t channel);
    int awdlPeerSendSta(const uint8_t *mac, uint8_t channel, int stage);
    int awdlPeerInstall(const uint8_t *mac, uint8_t channel);
    int awdlPeerRemove(void);
    uint8_t fAwdlPeerMac[6] = {0};
    uint8_t fAwdlPeerChannel = 0;
    bool fAwdlPeerInstalled = false;
    volatile int fAwdlPeerRemoveReq = 0;
    uint8_t fAwdlMac[6] = {0};
    bool fAwdlDevActive = false;
    uint32_t fAwdlTxAnnOk = 0, fAwdlTxAnnFail = 0;
    uint32_t fAwdlTxSvcOk = 0;
    uint32_t fAwdlTxVerifiedSvcOk = 0;
    int fAwdlRateIdx = -1;
    uint32_t fAwdlTxDataOk = 0, fAwdlTxDataFail = 0;
    uint32_t fAwdlTxBusy = 0;
    uint32_t fAwdlRxAction = 0, fAwdlRxData = 0, fAwdlRxErr = 0;
    uint32_t fAwdlRxAmsdu = 0, fAwdlRxAmsduSub = 0;
    uint32_t fAwdlRxDropped = 0;
    static constexpr uint32_t kAwdlRxQueueSize = 64;
    struct AwdlRxItem {
        mbuf_t packet;
        uint8_t chan;
        int32_t rssi;
        uint8_t action;
    };
    AwdlRxItem fAwdlRxQueue[kAwdlRxQueueSize] = {};
    uint32_t fAwdlRxqHead = 0, fAwdlRxqTail = 0;
    IOLock *fAwdlRxLock = nullptr;
#endif
    int mcuSetChannel(struct ieee80211com *ic, struct ieee80211_node *ni);
    int mcuSetAssociatedBss(struct ieee80211com *ic, struct ieee80211_node *ni,
                            bool associated);
    void teardownPeer(struct ieee80211com *ic, const char *tag);
    void serviceCrashRecovery();
    int mcuStaUpdate(struct ieee80211com *ic, struct ieee80211_node *ni, bool add, bool isnew);
    int mcuStaBssUpdate(struct ieee80211com *ic, struct ieee80211_node *ni);
    int mcuStaKeyUpdate(struct ieee80211com *ic, struct ieee80211_key *k, bool add);
    int mwxAuthTest(struct ieee80211com *ic);
    int mwxDataTest(struct ieee80211com *ic);
    int assocSetup(struct ieee80211com *ic);
    void scanStartAsync(struct ieee80211com *ic);
    void processPendingLinkDown(void);
    void reportRxTxProps(void);
#ifdef MTK_DIAG
    void reportRxTxPropsDiag(void);
#endif
    void *fOrigNewstate;
    uint32_t fNsCount, fNsScan, fNsAuth, fNsAssoc, fNsRun, fNsInit;
    uint32_t fNsLastOstate, fNsLastNstate;
    uint32_t fNsHist[8], fNsHistIdx;   /* packed (ostate<<8)|nstate ring */
    uint64_t fNsTs[8];                 /* mach tick at each transition */
    uint32_t fNsPort[8];               /* ni_port_valid(1)|ni_associd(2) at transition */
    uint32_t fRxCtrlN, fRxCtrlBar, fRxCtrlBa, fRxCtrlAck;
    uint32_t fRxCtrlRts, fRxCtrlCts, fRxCtrlOther;
    uint32_t fRxCtrlLastFc, fRxCtrlLastLen, fRxCtrlLastRxd1;
    uint32_t fRxCtrlBarRawLen;
    uint8_t  fRxCtrlBarRaw[32];
    uint64_t fRunTick;                 /* mach tick of last RUN entry */
    uint64_t fStuckTick;               /* mach tick of last stuck-port recovery */
    uint32_t fStuckReconnects;
    bool fStuckDirectTried;
    /* Early missing-M1 retry: AP deauths reason 2 ~3.1s after an ASSOC
     * whose 4-way handshake never starts (no EAPOL M1).  Retrying AUTH/
     * ASSOC ourselves once no EAPOL arrives for a short window clears the
     * stale AP session without waiting for the AP deauth + airportd's
     * ~11s rejoin delay. */
    uint32_t fRunEapolBase;
    uint32_t fEarlyRetryCount;
    bool fEarlyRetryDone;
    /* True from a power-on/wake enable() until the first port_valid: power
     * toggle AP recoveries often need several DEAUTH cycles, and early
     * retries only stretch each cycle (AP still deauths 3.1s after the last
     * ASSOC).  Cold boot keeps early retries; toggle uses the old cadence. */
    bool fPmWakeSession;
    bool fEverConnected;      /* any ni_port_valid since driver init */
    /* Boot/association event ring (ms tick + compact message). */
    char fEvtRing[192][88];
    volatile uint32_t fEvtRingIdx;
    uint32_t fEvtPubIdx;
    char fEvtPub[12288];
    bool fLastPortValid;
    uint32_t fEvtLastDeauthN, fEvtLastDisassocN;
    uint32_t fRxRxd3More, fRxRxd3End, fRxWidxLast;
    bool fScanActive;
    uint64_t fScanStartTick;
    uint8_t fLastRunBssid[6];
    uint8_t fLastRunChan, fLastRunBand;
    bool fLastRunValid;
    uint64_t fLastRunTick;
    uint8_t fJoinScanBssid[6], fJoinScanChan, fJoinScanBand;
    volatile bool fScanFastPending, fScanRestartReq, fScanTargetOnly, fScanTargetTried;
    volatile bool fScanFastDone;
    uint32_t fFastScanStreak;
    uint64_t fScanIdleTick;
    uint32_t fScanWatchdogCount;
    uint64_t fLastDeauthTick;
    uint64_t fWclLeaveTick;
    /* BSSID -> channel cache for join fast-scan (persists across disable). */
    uint8_t fBssChanBssid[16][6];
    uint8_t fBssChanNum[16];
    uint8_t fBssChanBand[16];
    uint64_t fBssChanTick[16];
    uint32_t fBssChanNext;
    void rememberBssChan(const uint8_t bssid[6], uint8_t chan);
    bool fCrashReported;
    /* Firmware error recovery (coredump / SER / MCU command timeout):
     * mirrors OpenBSD mwx_reset / Arxusion fullreset flow. */
    bool fCrashPending;
    bool fInReinit;
    uint32_t fCrashReason;
    uint32_t fCrashRecoveries;
    uint32_t fMcuTimeouts;
    uint32_t fMcuTimeoutStreak;
    uint64_t fLastRecoverTick;
    thread_call_t fRecoverCall;
    /* Diagnostic MTLV trigger: runs shutdownLeave() on a thread_call thread
     * (same context constraints as the XNU shutdown hook, separate from
     * pollRx so TXS completion continues to be processed). */
    thread_call_t fShutdownLeaveCall;
    bool fRecoverScheduled;
    bool fDeferDisable;
    uint32_t fAuthTestTries;
    uint64_t fAuthRetryTick;
    uint32_t fScanPolls, fScanAsyncRuns, fScanAsyncDone, fScanAsyncTimeout;
    int fBgScanReq;            /* P8: bgscan requested by net80211 */
    int fBgScanActive;         /* P8: firmware bgscan running while RUN */
    uint32_t fBgScanRuns, fBgScanDone, fBgScanTimeout;
    uint64_t fBgScanTick;
    uint64_t fBgScanEndTick;   /* P8: cooldown anchor after bgscan end */
    uint32_t fBgScanSkips;     /* P8: bgscan requests skipped in cooldown */
    uint8_t fBgScanCh[32];     /* P8: bgscan channel subset (channel numbers) */
    uint8_t fBgScanBand[32];   /* P8: bgscan subset band (1=2GHz, 2=5GHz) */
    int fBgScanNchan;          /* P8: bgscan subset count (0 = all channels) */
    uint32_t fRxData, fRxDataInjected;
    uint32_t fRxDataLen, fRxDataFc;
    uint32_t fDataTestTx, fDataTestOk, fDataTestRx;
    void *fOrigSetKey;
    void *fOrigDeleteKey;
    bool fInKeyUpdate;
    bool fHwCrypto;
    bool fHwCryptoOrig;      /* orig state for MTHW A/B */
    int fHwCryptoReq;        /* MTHW request: -1 none, 0 off, 1 on, 2 query, 3 on-default-DCR0, 4 on-hdrtrans */
    bool fWtblHdrTrans;      /* MTHW3: WTBL no_rx_trans=0 (hw RX hdr translation) */
    bool fHwDbg;             /* MTHW debug: capture RX descriptors/SN trace (off in normal use) */
    bool fRxProtDbgAll;      /* MTXD1: capture protected DATA descriptor in SW mode */
    /* Any-frame RX descriptor diagnostics while fHwCrypto is on */
    uint32_t fRxAnyDbgN, fRxAnyDbgOff, fRxAnyDbgLen, fRxAnyDbgRawN;
    uint32_t fRxAnyDbgRxd[6];
    uint8_t fRxAnyDbgFr[48];
    uint64_t fHwCryptoRevertTick; /* auto-revert deadline (0 = none) */
    bool fKeyPairValid, fKeyGroupValid;
    bool fTxForceFixed;     /* diag: force fixed rate for next TX frame */
    bool fTxNoStatus;       /* diag: skip TX_STATUS_HOST for current ping */
    bool fTxForceStatus;    /* diag: force TX_STATUS_HOST for burst marker */
    int fTxForceQidx;       /* diag: override q_idx for burst variant (-1 off) */
    uint32_t fTxPingSeq;
    uint32_t fBurstSubmitUs;
    uint32_t fBurstDmaUs;
    int fEdcaProfile;      /* EDCA experiment profile (0..10, 9=AP/default) */
    int fEdcaReqProfile;   /* pending marker-requested profile (-1 none) */
    int fTmacReq;          /* pending TMAC experiment request (-1 none) */
    int fPmReq;            /* pending PM/deep-sleep experiment (-1 none) */
    int fExpNoAck;         /* experiment: set MT_TXD3_NO_ACK */
    int fExpNoBaDis;       /* experiment: omit BA_DISABLE on hw-RA data */
    int fExpPktFmt;        /* experiment: TXD0 pkt fmt override (-1 CT) */
    int fDbgReq;           /* pending debug command (1 bcnft,2 rxpath,3 bsswtbl,4 regdump,5-8 bss slot) */
    int fBssSlotOverride;  /* temporary IFS_TIME slot override (-1 default 9) */
    uint8_t fBssidPin[6];  /* MTBP: optional pinned AP BSSID (all-zero = off) */
    uint8_t fBssidPinReq[6]; /* pending MTBP request */
    int fBssidPinReqFlag;  /* 1 = pending MTBP request */
    uint32_t fBssidPinFixes; /* DESBSSID self-heal reassertions */
    int fBssidPinBgReq;    /* MTBP...b: use roaming bgscan instead of full scan */
    int fBgScanRoam;       /* last bgscan was an auto-roam all-channel scan */
    int fRoamReq;          /* 1 = pending MTRM forced roaming bgscan */
    uint32_t fRoamReqCount; /* number of forced roam requests */
    char fCountryIE[3];    /* P8: 802.11d Country IE learned (alpha-2 + NUL) */
    uint32_t fCountrySrc;  /* P8: 0 none, 1 scan, 2 assoc resp, 3 own beacon */
    uint32_t fCountryUpdates; /* P8: country changes observed */
    uint32_t fCountryIeHits; /* P8: Country IE parse hits (including same) */
    int fCountryUpdated;   /* P8: pending COUNTRY_CODE_UPDATE event */
    uint32_t fRegSave[20]; /* saved TFCR0/TCR0/TRCR0/PCR0/MRCR/DRNGR/ATCR/ICR0 per band */
    uint32_t fAwSave[8];   /* saved AGG_AWSCR0(band,ac) for MTWRw experiment */
    uint32_t fAwProbeVal;  /* MTWRx/y: low16 value to write to AWSCR AC1/AC3 */
    uint32_t fDmasdSaveExt0; /* MTDM: saved WFDMA EXT0 before DMASHDL toggle */
    uint32_t fDmasdSaveSw;   /* MTDM: saved DMASHDL_SW_CONTROL */
    uint64_t fDmasdTick;     /* MTDM: tick when DMASHDL was changed */
    int fDmasdState;         /* MTDM: 1 = experiment applied (auto-revert) */
    uint32_t fArbAcSave[2];  /* MTAM: saved ARB_AC_MODE per band */
    uint64_t fArbAcTick;     /* MTAM: tick when ARB_AC_MODE was changed */
    int fArbAcState;         /* MTAM: 1 = experiment applied (auto-revert) */
    uint32_t fArbAcLast;     /* MTAM: last value written (diagnostic) */
    uint32_t fGloSave;       /* MTGC: saved WFDMA0_GLO_CFG */
    uint64_t fGloTick;       /* MTGC: tick when GLO_CFG was changed */
    int fGloState;           /* MTGC: 1 = experiment applied (auto-revert) */
    uint32_t fRegAddr;       /* MTRD/MTRB: register address to read */
    uint32_t fRegCount;      /* MTRB: number of registers (1..32) */
    uint32_t fRegWrAddr[4];  /* MTRW: addresses being written (up to 4) */
    uint32_t fRegWrVal;      /* MTRW: value to write (command scalar) */
    uint32_t fRegWrSave[4];  /* MTRW: saved original values */
    uint64_t fRegWrTick[4];  /* MTRW: tick when each register was written */
    int fRegWrState[4];      /* MTRW: 1 = slot active (auto-revert 8s) */
    uint64_t fRtsCheckTick;  /* periodic PCR1 self-heal timer */
    uint32_t fRtsFixCount;   /* number of PCR1 self-heal rewrites */
    uint64_t fRxFiltCheckTick; /* periodic RFCR relax watchdog */
    uint32_t fRxFiltFixCount;  /* RFCR relax rewrites by watchdog */
    uint32_t fRxDropOtherBss;  /* RX frames dropped: A2 != our BSSID */
    uint32_t fRxDropNotMe;     /* RX unicast frames dropped: A1 != ic_myaddr */
    int fRegSaveOk;
    int fRxBudget;         /* RX frames processed per poll (MTBZ marker) */
    int fRxBudgetChg;
    int fRxPollMax;        /* max data frames per rxPollDataRing call (MTRP) */
    int fTxBaEnable;       /* TX AMPDU capability enabled (default on) */
    int fTxBaPortSeen;     /* port_valid observed for current association */
    int fTxBaActive[8];    /* hardware TX BA configured per tid */
    int fTxBaActReq[8];    /* per-tid start pending (handleAmpduTxStart) */
    int fTxBaStopReq[8];   /* per-tid stop pending (handleAmpduTxStop) */
    uint16_t fTxBaReqSsn[8], fTxBaReqWin[8];
    int fTxBaLastRv;
    uint32_t fTxBaLastSt;
    int fTxBaLastTid;
    uint16_t fTxBaLastSsn, fTxBaLastWin;
    uint32_t fTxEapol, fRxEapol, fTxProt, fRxProt, fRxHwdec, fRxErrors;
    uint32_t fTxEapolKind[4], fRxEapolKind[4];
    uint32_t fRunDataRx, fRunBeaconRx, fRunProtRx;
    uint32_t fRunSnapLen;
    uint8_t fRunSnapValid, fRunSnapFc[2], fRunSnap[24];
    uint32_t fRunMgmtOther, fRunCtlRx;
    uint32_t fRunBaseData, fRunBaseBeacon, fRunBaseProt, fRunBaseMgmtOther;
    uint32_t fRunBaseCtl, fRunBaseNotMe, fRunBaseObss;
    uint32_t fTxMgmtSnapLen, fRxAssocSnapLen;
    uint8_t fTxMgmtSnap[128], fRxAssocSnap[128];
    uint32_t fPollTicks;
    uint32_t fLastStaState;
    uint32_t fRelWpaSig;   /* Release compact MtkWpa change detector */
    bool fScanPending;
    /* Force an OS link-down notification from pollRx (outside the WCL
     * command gate) when a SCAN transition leaves an active link without
     * calling proto newstate.  Without this, a leave/abort within 10s of an
     * AP deauth skips the link-down call and IO80211/airportd stay
     * "associated" with no data path (169.254 link-local, no internet). */
    bool fLinkDownPending;
    bool fInNewState;
    bool fPendingNsValid;
    int fPendingNs, fPendingNsArg;
    uint32_t fNsDeferred;
    uint32_t fTxFrames, fTxOk, fTxFail, fTxMgmt, fTxData, fTxBytes;
    uint32_t fTxSeq;
    uint16_t fTxLastPid;
    uint32_t fTxLastLen;
    uint32_t fTxLastRate;
    uint8_t fTxLastFc[2];
    uint8_t fTxWcid;
    bool fTxHoldValid;
    MwxDmaBuf fTxHold;
    MwxDmaBuf *fTxSlots;   /* per-TX-ring-slot persistent DMA buffer (P5 async TX) */
    MwxDmaBuf fTxOrphan[8]; /* timed-out sync TX buffers kept alive until teardown */
    uint32_t fTxOrphanN;
    void txDataReclaim();
    IOLock *fTxLock;
    volatile uint32_t fTxInProgress;
    uint32_t fTxRaceCount;
    uint32_t fRxAuthResp, fRxAssocResp;
    uint32_t fRxAction, fRxAmsdu, fRxAmpdu;
    uint32_t fRxHdrTrans, fRxHdrTransDrop, fRxCtlBar;
    uint8_t fMt7925RxTmp[4096];   /* P10-4d: MT7925 RX pad-strip/translated scratch */
    /* P10-4f: HDR_TRANS A-MSDU split-subframe assembler -> synthetic QoS A-MSDU */
    uint8_t fMt7925AmsduBuf[4096];
    uint32_t fMt7925AmsduLen;
    uint16_t fMt7925AmsduSeq;
    uint16_t fMt7925AmsduQos;
    uint64_t fMt7925AmsduTick;
    uint8_t fMt7925AmsduChan;
    int8_t fMt7925AmsduRssi;
    bool fMt7925AmsduHwdec;
    bool fMt7925AmsduActive;
    void mwx7925FlushTransAmsdu();
    uint32_t fActCount, fActLen;
    uint8_t fActBuf[32];
    uint32_t fBaRespN, fBaRespStatus, fBaRespTid, fBaRespBufsz;
    uint32_t fBaRespPolicy, fBaRespAmsdu, fBaRespTimeout;
    uint32_t fBaStarts, fBaStops, fBaLastTid, fBaLastSsn, fBaLastWin;
    int32_t fBaLastRv;
    uint32_t fBaLastSt;
    uint32_t fActionBssFix;
    uint32_t fQosAckPol[4];
    uint32_t fSnOk, fSnDup, fSnGap, fSnBack, fSnGapMiss;
    uint16_t fSnLast;
    bool fSnLastValid;
    /* MTHW SN trace: last 16 TID0 QoS SNs (flags: bit0 hwdec, bit1 ampdu) */
    uint16_t fSnTr[16];
    uint8_t fSnTrFl[16];
    uint32_t fSnTrIdx;
    uint64_t fRxAllocDurMax, fRxAllocDurSum;
    uint64_t fRxInputmDurMax, fRxInputmDurSum;
    uint64_t fRxParseDurMax, fRxParseDurSum;
    uint32_t fRxTimedN;
    uint32_t fRxParseDurN;
    /* fine-grained RX breakdown (rxInject prep/node/release, rxParseFrame loop) */
    uint64_t fRxPrepDurSum, fRxNodeDurSum, fRxRelDurSum;
    uint64_t fRxCopyDurSum, fRxSetDurSum;
    uint64_t fRxLoopDurSum, fRxLoopDurMax;
    uint32_t fRxLoopN;
    uint64_t fIfInputDurSum;
    uint32_t fIfInputDurN;
    int32_t fTxRssiAvg;
    uint32_t fTxRateLevel;
    uint32_t fTxRateBad;
    uint32_t fTxRateGood;
    uint32_t fStaStatus;
    bool fStaAdded;
    uint32_t fCurChan;
    uint8_t fCurChanCenter, fCurChanBw;
    bool fCurChanValid;
    bool fAuthTestDone;
    bool fFwLoaded;
    bool fMt7925BringupOnly;   /* P10-2t: MT7925 firmware/NIC-cap bring-up only
                                * (Connac2 scan/join/data paths gated off) */
    bool fMt7925PreInitOk;     /* P10-3a: MT7925 MDP/band/domain/RX-filter preinit ok */
    /* P10-3b: MT7925 hw scan / scan-done / data-ring scan result injection */
    int mwx7925ScanStart(struct ieee80211com *ic);
    int mwx7925ScanStartEx(struct ieee80211com *ic, const uint8_t *chans,
                           const uint8_t *bands, int n, uint16_t dwell);
    int mwx7925ScanCancel();
    int pollRxMt7925();
    int mwx7925PollRxScan();
    int mwx7925HandleRxPacket(const uint8_t *buf, uint32_t plen);
    int mwx7925HandleTxs(const uint8_t *buf, uint32_t plen, bool mcuPath);
    int mwx7925HandleTxFree(const uint8_t *buf, uint32_t plen);
    int mwx7925ScanTest(struct ieee80211com *ic, bool leaveScan);
    int mcuFwEfuseReadMt7925(uint32_t off, uint8_t *val);
    int mcuPwrSendMt7925(const uint8_t *req, uint32_t len);
    int mwx7925PwrSetup();
    int mwx7925ReadAcpiTable(const char *name, uint8_t *out, uint32_t max);
    int mwx7925DomainSetup(const char *ccArg);
    void mwx7925CountrySelect(char out[3], const char **srcOut);
    char fOsCountry[3];        /* P10-4m: country set by OS/WCL setCOUNTRY_CODE */
    char fMt7925Country[3];    /* P10-4m: country last applied to MT7925 */
    bool fMt7925CountryPending;/* P10-4m: re-apply domain+CLC/SKU when safe */
    uint32_t fMt7925CountryChanges;
    uint8_t *fMt7925Clc;       /* P10-4j: copied FW_TYPE_CLC region from RAM fw */
    uint32_t fMt7925ClcLen;
    uint8_t fMt7925HifIdle;    /* P10-4x: HIF_CTRL suspend-idle event seen */
    uint8_t fMt7925HifResumed; /* P10-4x: HIF_CTRL resume event seen */
    uint32_t fMt7925HifEvents; /* P10-4x: HIF_CTRL unsolicited events parsed */
    bool fMt7925ScanActive;
    bool fMt7925ScanDone;
    uint8_t fMt7925ScanSeq;
    uint32_t fMt7925ScanStartNs;
    uint32_t fMt7925ScanRuns, fMt7925ScanDones, fMt7925ScanTimeouts;
    uint32_t fMt7925ScanRxFrames, fMt7925ScanBcn, fMt7925ScanProbe;
    uint32_t fMt7925ScanInjected, fMt7925ScanInjectFail;
    uint32_t fMt7925ScanBeacons, fMt7925ScanSeqDone;
    bool fMacInited;
    uint8_t fRealMac[6];
    bool fHaveMac;
    uint8_t fNicNss;
    uint8_t fNicHwPath;
    char fFwVer[16];
    char fFwBuild[16];

    struct ieee80211com *fIc;
    bool fAttached;

    // P2: BAR0 MMIO window + chip identity
    IOPCIDevice *fPciDev;
    IOMemoryMap *fBarMap;
    bus_space_handle_t fBarHandle;
    bus_size_t fBarSize;
    uint32_t fChipId;
    MwxHwType fHwType;
    uint32_t fHwRev;
    bool fHwMapped;
    bool fPmHandshakeFailed;    /* MCU hung at probe; try NIC_POWER_CTRL restart after DMA init */
};

#endif /* MtkMwx_hpp */
