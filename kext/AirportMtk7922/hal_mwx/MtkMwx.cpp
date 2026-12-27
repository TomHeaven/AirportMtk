/*
 * MtkMwx.cpp — MediaTek MT7922 (14c3:0616) HAL for AirportMtk7922.
 *
 * P1: "stub HAL that really attaches".
 *   - mtk_match() binds only to the MediaTek MT7922 PCI IDs.
 *   - attach() initialises a plain, hardware-less struct ieee80211com on top
 *     of itl80211 (channels, rates, if_attach / ieee80211_ifattach /
 *     ieee80211_media_init) plus the minimal ifnet callbacks (ioctl, start,
 *     watchdog). No PCIe BAR access, no firmware, no interrupts yet: the
 *     net80211 state machine stays in IEEE80211_S_INIT so nothing touches the
 *     chip. This lets the IO80211 bridge attach and publish the interface
 *     (en2) next to the existing Intel AirportItlwm (en1).
 *   - P2 replaces the stub body with the real mwx(4) bring-up.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <HAL/MtkTcpDiag.h>
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
#include <HAL/Awdl/AWDLChannels.hpp>
#include <HAL/MtkAwdlAnnouncement.hpp>
#endif
#include <mach/mach_time.h>
#include <stdarg.h>
#include "MtkMwx.hpp"
#include <HAL/MtkBuildDiag.hpp>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include "mtk_mwx_reg.h"
#include "Mwx7925Reg.h"
#include "Mwx7925Dma.h"
#include "Mwx7925Mcu.h"
#include "Mwx7925McuRx.h"
#include "Mwx7925Fw.h"
#include "Mwx7925Cfg.h"
#include "Mwx7925Chan.h"
#include "Mwx7925Rxd.h"
#include "Mwx7925Sta.h"
#include "Mwx7925Txwi.h"
#include "Mwx7925Txp.h"
#include "Mwx7925Txs.h"
#include "Mwx7925TxFree.h"
#include "Mwx7925Pwr.h"
extern "C" {
extern uint32_t gMtkDelivOk, gMtkDelivDup, gMtkDelivGap, gMtkDelivBack, gMtkDelivMiss;
}


#include <sys/errno.h>
#include <net/ethernet.h>
#include <net80211/ieee80211_var.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <net80211/ieee80211_node.h>
#include <net80211/ieee80211_priv.h>
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
#include <HAL/MtkAwdlDiagnostics.hpp>
void mtkAwdlRxKick(IOEthernetController *);
#endif
#include <FwData.h>

/* RFCR drop bits cleared during scan/join. When AWDL is armed, also clear
 * A2/A3 address filters + multicast-filtered so AWDL Action/Data frames
 * (addr2 = peer AWDL MAC, addr3 = AWDL BSSID 00:25:00:ff:94:73) are not
 * dropped by the MAC receive filter. */
static void *
mtk_append_tlv(uint8_t *buf, size_t *off, size_t cap, uint16_t tag,
               size_t total_len, uint16_t *num);

static uint32_t
mtkRfcrRelaxMask(void)
{
    uint32_t mask = 0x00000020U | 0x00000040U | 0x00000800U |
                    0x00020000U | 0x00040000U | 0x00080000U;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (mtk_awdl_diagnostics_enabled())
        mask |= 0x00000080U | 0x00000100U | 0x00000200U | 0x00000400U;
#endif
    return mask;
}

/* P7 RX cross-poll batch accumulation experiment (MTAC marker):
 * hold data frames across polls and flush if_input when gRxAccumTarget
 * frames accumulated or gRxAccumTimeoutUs elapsed (bounded latency). */
static struct mbuf_list gRxHold = MBUF_LIST_INITIALIZER();
static uint64_t gRxHoldTick;
static int gRxAccumTarget;
static uint32_t gRxAccumTimeoutUs;
static uint32_t gRxAccumFlushes;
static uint32_t gRxAccumMaxBatch;
static int gRxAccumChg;

/* Idle RX poll interval in microseconds (used by AirportMtk7922::
 * rxPollAction when the previous poll found no work).  Default 1ms;
 * runtime experiment marker MTPI<c> sets it (0/def=1000, 1=500, 2=250,
 * 3=125).  Lower values reduce RX discovery latency for TCP ACKs at the
 * cost of more empty polls. */
/* Idle RX poll interval (us). 250us measured on 2026-12-26 via MTPI2:
 * ping en3 avg 6.9ms (vs 7.8ms @1ms), curl 23.3 MB/s (vs 22.0 MB/s).
 * Active polls still use 100us (V2 rxPollAction). */
int gMtkIdlePollUs = 250;

/* P8: 802.11d Country IE (element id 7).  Layout:
 *   tag(1)=7 | len(1) | country string(3, e.g. "CN ") | optional channel triples
 * Return 1 and fill out[0..1] (uppercase alpha-2 + NUL) if a valid country
 * string is present in the IE area [off, flen). */
static int
mtk_ie_parse_country(const uint8_t *fr, uint32_t flen, uint32_t off, char out[3])
{
    uint32_t p = off;
    while (p + 2 <= flen) {
        uint8_t tag = fr[p];
        uint8_t tlen = fr[p + 1];
        if (p + 2 + (uint32_t)tlen > flen)
            break;
        if (tag == IEEE80211_ELEMID_COUNTRY && tlen >= 2) {
            uint8_t c0 = fr[p + 2], c1 = fr[p + 3];
            if (c0 >= 'A' && c0 <= 'Z' && c1 >= 'A' && c1 <= 'Z') {
                out[0] = (char)c0;
                out[1] = (char)c1;
                out[2] = '\0';
                return 1;
            }
        }
        p += 2 + (uint32_t)tlen;
    }
    return 0;
}

#define super MtkHalService
OSDefineMetaClassAndStructors(MtkMwx, MtkHalService)

static const char *kMtkStubFwVersion = "p1-stub";
static const char *kMtkStubFwName = "MT7922 (P1 stub)";
static const char *kMtkStubCountryCode = "00";

static int mtk_eapol_kind(const uint8_t *p, uint32_t avail);

/* P4: net80211 newstate hook (async hw scan + AUTH channel/STA setup) */
typedef int (*mtk_newstate_fn)(struct ieee80211com *, enum ieee80211_state, int);

static int
mtk_newstate_glue(struct ieee80211com *ic, enum ieee80211_state nstate, int arg)
{
    MtkMwx *self = NULL;

    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self == NULL)
        return 0;
    return self->handleNewState(ic, (int)nstate, arg);
}

#ifdef AIRPORT_WCL
/* WCL lifecycle notification (macOS 15.2+/26): called from HAL enable/disable
 * to drive DriverAvailable / ResetInterface messages in WCL.cpp. */
static void
mtk_wcl_notify(struct ieee80211com *ic, int code)
{
    if (ic != NULL && ic->ic_event_handler != NULL)
        (*ic->ic_event_handler)(ic, code, NULL);
}
#endif

/* P4: WPA2 key offload callbacks (OpenBSD mwx_set_key/mwx_delete_key) */
typedef int (*mtk_setkey_fn)(struct ieee80211com *, struct ieee80211_node *,
                             struct ieee80211_key *);
typedef void (*mtk_delkey_fn)(struct ieee80211com *, struct ieee80211_node *,
                              struct ieee80211_key *);

static int
mtk_set_key_glue(struct ieee80211com *ic, struct ieee80211_node *ni,
                 struct ieee80211_key *k)
{
    MtkMwx *self = NULL;

    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self == NULL)
        return EINVAL;
    return self->handleSetKey(ic, ni, k);
}

static void
mtk_del_key_glue(struct ieee80211com *ic, struct ieee80211_node *ni,
                 struct ieee80211_key *k)
{
    MtkMwx *self = NULL;

    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self != NULL)
        self->handleDeleteKey(ic, ni, k);
}

/*
 * Placeholder MAC address, locally administered unicast (0x02), used until P2
 * reads the real address from the chip's efuse. Must not collide with the
 * Intel card's address.
 */
static const u_int8_t kMtkStubMac[IEEE80211_ADDR_LEN] = {
    0x02, 0x4d, 0x54, 0x4b, 0x00, 0x01      /* 02:4d:54:4b:00:01 ("MTK") */
};

/* P5: net80211 AMPDU RX start/stop callbacks.  Accept the AP's ADDBA
 * request only if the firmware WTBL BA recipient entry was configured
 * successfully; otherwise return an error so net80211 replies REFUSED. */
static int
mtk_ampdu_rx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
                   u_int8_t tid)
{
    MtkMwx *self = NULL;
    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self == NULL)
        return EOPNOTSUPP;
    return self->handleAmpduRxStart(ic, ni, tid);
}

static void
mtk_ampdu_rx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
                  u_int8_t tid)
{
    MtkMwx *self = NULL;
    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self != NULL)
        self->handleAmpduRxStop(ic, ni, tid);
}

static int
mtk_ampdu_tx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
                   u_int8_t tid)
{
    MtkMwx *self = NULL;
    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self == NULL)
        return EOPNOTSUPP;
    return self->handleAmpduTxStart(ic, ni, tid);
}

static void
mtk_ampdu_tx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
                  u_int8_t tid)
{
    MtkMwx *self = NULL;
    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self != NULL)
        self->handleAmpduTxStop(ic, ni, tid);
}

/* P8: net80211 background-scan hook (ieee80211_begin_cache_bgscan()).
 * Must return 0 so net80211 sets IEEE80211_F_BGSCAN; the actual firmware
 * scan is started from pollRx() (single owner of the MCU rings). */
static int
mtk_bgscan_start(struct ieee80211com *ic)
{
    MtkMwx *self = NULL;
    if (ic != NULL && ic->ic_softc != NULL)
        self = (MtkMwx *)ic->ic_softc;
    if (self == NULL)
        return EOPNOTSUPP;
    return self->handleBgscanStart(ic);
}

/* ---- minimal net80211 / ifnet callbacks (no hardware behind them yet) ---- */

static void
mtk_stub_start(struct _ifnet *ifp)
{
    struct ieee80211com *ic = (struct ieee80211com *)ifp;
    MtkMwx *self = (MtkMwx *)ifp->if_softc;
    mbuf_t m;

    if (self != NULL) {
        self->startTx(ifp);
        return;
    }
    /* P1 fallback: no HAL instance -> drop frames. */
    while ((m = mq_dequeue(&ic->ic_mgtq)) != NULL)
        mbuf_freem(m);
    while ((m = ifq_dequeue(&ifp->if_snd)) != NULL) {
        mbuf_freem(m);
        if (ifp->netStat != NULL)
            ifp->netStat->outputErrors++;
    }
}

static void
mtk_stub_watchdog(struct _ifnet *ifp)
{
    ifp->if_timer = 0;
    ieee80211_watchdog(ifp);
}

static int
mtk_stub_ioctl(struct _ifnet *ifp, u_long cmd, caddr_t data)
{
    switch (cmd) {
    case SIOCSIFADDR:
        ifp->if_flags |= IFF_UP;
        /* FALLTHROUGH */
    case SIOCSIFFLAGS:
        /* P1: no hardware to start or stop. */
        return 0;
    default:
        return ieee80211_ioctl(ifp, cmd, data);
    }
}

/*
 * Populate ic_channels[] with the standard 2.4 GHz (1-13) and 5 GHz
 * non-DFS channels. ieee80211_channel_init() derives ic_modecaps from the
 * channel flags during ieee80211_ifattach().
 */
static void
mtk_stub_init_channels(struct ieee80211com *ic, bool vht160_supported)
{
    struct ieee80211_channel *c;
    int ch;

    for (ch = 1; ch <= 13; ch++) {
        c = &ic->ic_channels[ch];
        c->ic_flags = IEEE80211_CHAN_2GHZ | IEEE80211_CHAN_CCK |
                      IEEE80211_CHAN_OFDM | IEEE80211_CHAN_DYN |
                      IEEE80211_CHAN_HT20;
        c->ic_freq = ieee80211_ieee2mhz(ch, IEEE80211_CHAN_2GHZ);
    }
    for (ch = 36; ch <= 64; ch += 4) {
        c = &ic->ic_channels[ch];
        c->ic_flags = IEEE80211_CHAN_5GHZ | IEEE80211_CHAN_OFDM |
                      IEEE80211_CHAN_HT20;
        c->ic_freq = ieee80211_ieee2mhz(ch, IEEE80211_CHAN_5GHZ);
    }
    for (ch = 100; ch <= 144; ch += 4) {
        c = &ic->ic_channels[ch];
        c->ic_flags = IEEE80211_CHAN_5GHZ | IEEE80211_CHAN_OFDM |
                      IEEE80211_CHAN_HT20;
        c->ic_freq = ieee80211_ieee2mhz(ch, IEEE80211_CHAN_5GHZ);
    }
    for (ch = 149; ch <= 165; ch += 4) {
        c = &ic->ic_channels[ch];
        c->ic_flags = IEEE80211_CHAN_5GHZ | IEEE80211_CHAN_OFDM |
                      IEEE80211_CHAN_HT20;
        c->ic_freq = ieee80211_ieee2mhz(ch, IEEE80211_CHAN_5GHZ);
    }
    /* 5GHz HT40 channel pairing (primary U/D); ch165 stays HT20. */
    {
        static const uint8_t up[] = { 36, 44, 52, 60, 100, 108, 116,
                                      124, 132, 140, 149, 157 };
        static const uint8_t dn[] = { 40, 48, 56, 64, 104, 112, 120,
                                      128, 136, 144, 153, 161 };
        static const uint8_t vht80[] = {
            36, 40, 44, 48, 52, 56, 60, 64,
            100, 104, 108, 112, 116, 120, 124, 128,
            132, 136, 140, 144, 149, 153, 157, 161
        };
        size_t i;
        for (i = 0; i < sizeof(up); i++)
            ic->ic_channels[up[i]].ic_flags |= IEEE80211_CHAN_HT40U | IEEE80211_CHAN_VHT40U;
        for (i = 0; i < sizeof(dn); i++)
            ic->ic_channels[dn[i]].ic_flags |= IEEE80211_CHAN_HT40D | IEEE80211_CHAN_VHT40D;
        /* 80MHz-capable primary channels (blocks centered on 42/58/106/
         * 122/138/155).  Mirrors itlwm iwm_setup_channels() NVM 80MHz
         * flag; IEEE80211_CHAN_VHT80 drives macOS supported-80MHz
         * reporting and IS_CHAN_AC modecap detection. */
        for (i = 0; i < sizeof(vht80); i++)
            ic->ic_channels[vht80[i]].ic_flags |= IEEE80211_CHAN_VHT80;
        /* 160MHz-capable 5GHz channels (UNII-1+2A 36-64 center ch50;
         * UNII-2C 100-128 center ch114).  Advisory for net80211/macOS;
         * actual width is chosen by ieee80211_vht_negotiate() from the
         * AP's VHT Operation IE and our advertised VHT capabilities. */
        if (vht160_supported) {
            static const uint8_t vht160[] = {
                36, 40, 44, 48, 52, 56, 60, 64,
                100, 104, 108, 112, 116, 120, 124, 128
            };
            for (i = 0; i < sizeof(vht160); i++)
                ic->ic_channels[vht160[i]].ic_flags |= IEEE80211_CHAN_VHT160;
        }
        for (i = 0; i < sizeof(up); i++)
            ic->ic_channels[up[i]].ic_flags |= IEEE80211_CHAN_VHT20;
        for (i = 0; i < sizeof(dn); i++)
            ic->ic_channels[dn[i]].ic_flags |= IEEE80211_CHAN_VHT20;
        /* HT20-only 5GHz channels (ch165) still get VHT20. */
        if (ic->ic_channels[165].ic_flags)
            ic->ic_channels[165].ic_flags |= IEEE80211_CHAN_VHT20;
    }
}

/* ------------------------------------------------------------------------
 * P2 hardware bring-up: B1 (BAR0 + HIF L1 remap register access)
 *                       B3 (MT_CONN_ON_LPCTL pmctrl handshake)
 * Ported from OpenBSD sys/dev/pci/if_mwx.c (if_mwx.c: mt7921_fixed_map,
 * mwx_reg_addr, mwx_poll, mwx_mcu_fw_pmctrl, mwx_mcu_drv_pmctrl).
 * ------------------------------------------------------------------------ */

/* Fixed register map for MT7921/MT7922: { phys, maps (BAR0 offset), size } */
static const struct mtk_mwx_reg_map {
    uint32_t phys;
    uint32_t maps;
    uint32_t size;
} mt7921_fixed_map[] = {
    { 0x820d0000, 0x30000, 0x10000 }, /* WF_LMAC_TOP (WF_WTBLON) */
    { 0x820ed000, 0x24800, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_MIB) */
    { 0x820e4000, 0x21000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_TMAC) */
    { 0x820e7000, 0x21e00, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_DMA) */
    { 0x820eb000, 0x24200, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_LPON) */
    { 0x820e2000, 0x20800, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_AGG) */
    { 0x820e3000, 0x20c00, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_ARB) */
    { 0x820e5000, 0x21400, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_RMAC) */
    { 0x00400000, 0x80000, 0x10000 }, /* WF_MCU_SYSRAM */
    { 0x00410000, 0x90000, 0x10000 }, /* WF_MCU_SYSRAM (conf register) */
    { 0x40000000, 0x70000, 0x10000 }, /* WF_UMAC_SYSRAM */
    { 0x54000000, 0x02000, 0x01000 }, /* WFDMA PCIE0 MCU DMA0 */
    { 0x55000000, 0x03000, 0x01000 }, /* WFDMA PCIE0 MCU DMA1 */
    { 0x58000000, 0x06000, 0x01000 }, /* WFDMA PCIE1 MCU DMA0 (MEM_DMA) */
    { 0x59000000, 0x07000, 0x01000 }, /* WFDMA PCIE1 MCU DMA1 */
    { 0x7c000000, 0xf0000, 0x10000 }, /* CONN_INFRA */
    { 0x7c020000, 0xd0000, 0x10000 }, /* CONN_INFRA, WFDMA */
    { 0x7c060000, 0xe0000, 0x10000 }, /* CONN_INFRA, conn_host_csr_top */
    { 0x80020000, 0xb0000, 0x10000 }, /* WF_TOP_MISC_OFF */
    { 0x81020000, 0xc0000, 0x10000 }, /* WF_TOP_MISC_ON */
    { 0x820c0000, 0x08000, 0x04000 }, /* WF_UMAC_TOP (PLE) */
    { 0x820c8000, 0x0c000, 0x02000 }, /* WF_UMAC_TOP (PSE) */
    { 0x820cc000, 0x0e000, 0x01000 }, /* WF_UMAC_TOP (PP) */
    { 0x820cd000, 0x0f000, 0x01000 }, /* WF_MDP_TOP */
    { 0x74030000, 0x10000, 0x10000 }, /* PCIE_MAC_IREG */
    { 0x820ce000, 0x21c00, 0x00200 }, /* WF_LMAC_TOP (WF_SEC) */
    { 0x820cf000, 0x22000, 0x01000 }, /* WF_LMAC_TOP (WF_PF) */
    { 0x820e0000, 0x20000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_CFG) */
    { 0x820e1000, 0x20400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_TRB) */
    { 0x820e9000, 0x23400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_WTBLOFF) */
    { 0x820ea000, 0x24000, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_ETBF) */
    { 0x820ec000, 0x24600, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_INT) */
    { 0x820f0000, 0xa0000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_CFG) */
    { 0x820f1000, 0xa0600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_TRB) */
    { 0x820f2000, 0xa0800, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_AGG) */
    { 0x820f3000, 0xa0c00, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_ARB) */
    { 0x820f4000, 0xa1000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_TMAC) */
    { 0x820f5000, 0xa1400, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_RMAC) */
    { 0x820f7000, 0xa1e00, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_DMA) */
    { 0x820f9000, 0xa3400, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_WTBLOFF) */
    { 0x820fa000, 0xa4000, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_ETBF) */
    { 0x820fb000, 0xa4200, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_LPON) */
    { 0x820fc000, 0xa4600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_INT) */
    { 0x820fd000, 0xa4800, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_MIB) */
};

static inline void
mtk_mwx_barrier(void)
{
    __sync_synchronize();
}

/* WFDMA interrupt mask per HAL family (P10-1d: MT7925 Connac3 branch; the
 * Connac2 value is unchanged so MT7922 behaviour stays identical). */
static uint32_t
mtk_wfdma_intr_mask(enum MwxHwType t)
{
    if (t == MWX_HW_MT7925)
        return MWX7925_INT_RX_DONE_ALL | MWX7925_INT_TX_DONE_ALL |
               MWX7925_INT_MCU_CMD;
    return MT_WFDMA_INTR_MASK;
}

/* RX ring descriptor ctrl.  Linux mt76_dma_add_rx_buf does not set
 * LAST_SEC0; OpenBSD mwx_buf_fill sets it only for non-MT7925 hardware
 * (MT7925 RX buffers intentionally omit LAST_SEC0). */
static inline uint32_t
mtk_rx_desc_ctrl(enum MwxHwType t, uint32_t len)
{
    uint32_t ctrl = MT_DMA_CTL_SD_LEN0(len);
    if (t != MWX_HW_MT7925)
        ctrl |= MT_DMA_CTL_LAST_SEC0;
    return ctrl;
}

/* Translate a bus address to a BAR0 offset (HIF L1 remap for CONN_ON/TOP regs). */
uint32_t MtkMwx::
regAddr(uint32_t reg)
{
    if (fHwType == MWX_HW_MT7925) {
        /* P10-1d: Connac3 fixed map + L1 remap window (OpenBSD
         * mwx_reg_addr/mt7925_map_reg_l1; low_limit 0x200000). */
        uint32_t out = 0;
        if (mwx7925RegMapDirect(reg, &out))
            return out;
        if (mwx7925RegIsL1(reg)) {
            volatile uint32_t *remap =
                (volatile uint32_t *)(fBarHandle + MWX7925_HIF_REMAP_L1);
            uint32_t v = *remap;
            v = (v & ~MWX7925_HIF_REMAP_L1_MASK) |
                mwx7925RegL1RemapValue(reg);
            *remap = v;
            mtk_mwx_barrier();
            (void)*remap;
            mtk_mwx_barrier();
            return mwx7925RegL1Offset(reg);
        }
        XYLog("%s: unsupported MT7925 register 0x%08x\n", __FUNCTION__, reg);
        return 0;
    }
    if (reg < 0x100000)
        return reg;

    for (size_t i = 0; i < sizeof(mt7921_fixed_map) / sizeof(mt7921_fixed_map[0]); i++) {
        uint32_t offset;
        if (reg < mt7921_fixed_map[i].phys)
            continue;
        offset = reg - mt7921_fixed_map[i].phys;
        if (offset > mt7921_fixed_map[i].size)
            continue;
        return mt7921_fixed_map[i].maps + offset;
    }

    if ((reg >= 0x18000000 && reg < 0x18c00000) ||
        (reg >= 0x70000000 && reg < 0x78000000) ||
        (reg >= 0x7c000000 && reg < 0x7c400000)) {
        /* mt7921_map_reg_l1(): program the remap window, access via +0x40000 */
        uint32_t offset = MWX_HIF_REG_OFFSET(reg);
        uint32_t base = MWX_HIF_REG_BASE(reg) << MT7921_HIF_REMAP_L1_SHIFT;
        volatile uint32_t *remap = (volatile uint32_t *)(fBarHandle + MT7921_HIF_REMAP_L1);
        uint32_t v = *remap;
        v = (v & ~MT7921_HIF_REMAP_L1_MASK) | (base & MT7921_HIF_REMAP_L1_MASK);
        *remap = v;
        mtk_mwx_barrier();
        /* Linux mt7921_reg_map_l1(): "use read to push write" — without
         * flushing the posted remap write, the next MMIO access can land in
         * the previous L1 window. */
        (void)*remap;
        mtk_mwx_barrier();
        return MT7921_HIF_REMAP_BASE_L1 + offset;
    }

    XYLog("%s: unsupported register 0x%08x\n", __FUNCTION__, reg);
    return 0;
}

uint32_t MtkMwx::
regRead(uint32_t reg)
{
    uint32_t addr = regAddr(reg);
    return *(volatile uint32_t *)(fBarHandle + addr);
}

void MtkMwx::
regWrite(uint32_t reg, uint32_t val)
{
    uint32_t addr = regAddr(reg);
    *(volatile uint32_t *)(fBarHandle + addr) = val;
    mtk_mwx_barrier();
}

uint32_t MtkMwx::
regRmw(uint32_t reg, uint32_t val, uint32_t mask)
{
    uint32_t addr = regAddr(reg);
    volatile uint32_t *p = (volatile uint32_t *)(fBarHandle + addr);
    val |= *p & ~mask;
    *p = val;
    mtk_mwx_barrier();
    return val;
}

int MtkMwx::
regPoll(uint32_t reg, uint32_t val, uint32_t mask, int timeoutMs)
{
    uint32_t cur = 0;
    int timeout = timeoutMs * 10;   /* 100 us per iteration */

    do {
        cur = regRead(reg) & mask;
        if (cur == val)
            return 0;
        IODelay(100);
    } while (timeout-- > 0);

    XYLog("%s: poll timeout reg 0x%x want 0x%x mask 0x%x cur 0x%x\n",
          __FUNCTION__, reg, val, mask, cur);
    return ETIMEDOUT;
}

/* B3: take MCU ownership from firmware, then hand it to the driver. */
int MtkMwx::
mcuFwPmctrl()
{
    int i;

    for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
        regWrite(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_SET_OWN);
        if (regPoll(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC, 4, 50) == 0)
            break;
    }
    if (i == MWX_MCU_INIT_RETRY_COUNT) {
        MTK_ERR("%s: firmware own failed\n", __FUNCTION__);
        return EIO;
    }
    return 0;
}

int MtkMwx::
mcuDrvPmctrl()
{
    int i;

    for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
        regWrite(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
        IODelay(3000);  /* 3 ms */
        if (regPoll(MT_CONN_ON_LPCTL, 0, PCIE_LPCR_HOST_OWN_SYNC, 50) == 0)
            break;
    }
    if (i == MWX_MCU_INIT_RETRY_COUNT) {
        MTK_ERR("%s: driver own failed\n", __FUNCTION__);
        return EIO;
    }
    return 0;
}

/*
 * B4/B5: wake the MCU RX path, reset WFSYS and keep host interrupts masked
 * until the DMA rings exist. Ported from OpenBSD if_mwx.c (mwx_attach:
 * mwx_set(MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE) -> mwx_wfsys_reset
 * -> MT_WFDMA0_HOST_INT_ENA = 0, MT_PCIE_MAC_INT_ENABLE = 0xff).
 */
int MtkMwx::
hwWfsysReset()
{
    uint32_t rstReg = (fHwType == MWX_HW_MT7925) ? MWX7925_WFSYS_SW_RST_B :
                      MT_WFSYS_SW_RST_B;
    regRmw(MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE, MT_MCU_CMD_WAKE_RX_PCIE);

    regRmw(rstReg, 0, WFSYS_SW_RST_B);                /* assert reset */
    IODelay(50 * 1000);                               /* 50 ms */
    regRmw(rstReg, WFSYS_SW_RST_B, WFSYS_SW_RST_B);   /* release reset */

    if (regPoll(rstReg, WFSYS_SW_INIT_DONE, WFSYS_SW_INIT_DONE, 500) != 0) {
        MTK_ERR("%s: WFSYS reset timeout (reg=0x%08x)\n", __FUNCTION__, rstReg);
        return ETIMEDOUT;
    }
    return 0;
}

void MtkMwx::
hwIntMask()
{
    regWrite(MT_WFDMA0_HOST_INT_ENA, 0);
    regWrite(MT_PCIE_MAC_INT_ENABLE, 0xff);
}

/* P10-2q: MT7925 WFDMA extra programming after TX/RX DMA enable
 * (OpenBSD mwx_dma_enable MT7925 branch / Linux Mwx7925Dma.h 21-step plan):
 * UWFDMA0_GLO_CFG_EXT1 bit28 + interrupt priority registers.  RST_DRX_PTR is
 * written alongside RST_DTX_PTR at the call sites. */
void MtkMwx::
hwWfdmaMt7925Extras()
{
    if (fHwType != MWX_HW_MT7925)
        return;
    regRmw(MWX7925_UWFDMA0_GLO_CFG_EXT1,
           MWX7925_UWFDMA0_GLO_CFG_EXT1_BIT28,
           MWX7925_UWFDMA0_GLO_CFG_EXT1_BIT28);
    regRmw(MWX7925_WFDMA0_INT_RX_PRI,
           MWX7925_WFDMA0_INT_RX_PRI_VAL,
           MWX7925_WFDMA0_INT_RX_PRI_VAL);
    regRmw(MWX7925_WFDMA0_INT_TX_PRI,
           MWX7925_WFDMA0_INT_TX_PRI_VAL,
           MWX7925_WFDMA0_INT_TX_PRI_VAL);
}


/* ======================== P2 B6: DMA rings + WFDMA0 ======================== */

bool MtkMwx::
dmaAlloc(MwxDmaBuf *b, size_t size, uint32_t align)
{
    IOBufferMemoryDescriptor *bmd;
    IODMACommand *cmd;
    IODMACommand::Segment64 seg;
    UInt64 ofs = 0;
    UInt32 nsegs = 1;

    memset(b, 0, sizeof(*b));
    /* Cacheable (write-back) coherent DMA memory.  kIOMapInhibitCache made
     * every CPU read of RX ring data uncached: memcpy of a 1500-byte frame
     * from the RX ring into an mbuf took ~53 us (measured via MtkTiming
     * split.copy_avg) and dominated per-frame RX cost.  x86 PCIe DMA is
     * hardware-coherent, and regWrite()/__sync_synchronize() order the CPU
     * descriptor writes before the doorbell MMIO write. */
    bmd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            size, DMA_BIT_MASK(32));
    if (bmd == NULL)
        return false;
    if (bmd->prepare() != kIOReturnSuccess) {
        bmd->release();
        return false;
    }
    cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0,
            IODMACommand::kMapped, 0, align);
    if (cmd == NULL) {
        bmd->complete();
        bmd->release();
        return false;
    }
    if (cmd->setMemoryDescriptor(bmd) != kIOReturnSuccess ||
        cmd->gen64IOVMSegments(&ofs, &seg, &nsegs) != kIOReturnSuccess || nsegs != 1 ||
        seg.fIOVMAddr > 0xffffffffULL ||
        seg.fIOVMAddr + size - 1 > 0xffffffffULL) {
        cmd->clearMemoryDescriptor();
        cmd->release();
        bmd->complete();
        bmd->release();
        return false;
    }
    b->bmd = bmd;
    b->cmd = cmd;
    b->vaddr = bmd->getBytesNoCopy();
    b->paddr = seg.fIOVMAddr;
    b->size = size;
    memset(b->vaddr, 0, size);
    return true;
}

void MtkMwx::
dmaFree(MwxDmaBuf *b)
{
    if (b == NULL)
        return;
    if (b->cmd != NULL) {
        b->cmd->clearMemoryDescriptor();
        b->cmd->release();
    }
    if (b->bmd != NULL) {
        b->bmd->complete();
        b->bmd->release();
    }
    memset(b, 0, sizeof(*b));
}

void MtkMwx::
dmaQueueReset(MwxDmaQueue *q)
{
    struct mtk_mwx_desc *d;
    uint32_t i;

    if (q->desc.vaddr == NULL)
        return;
    d = (struct mtk_mwx_desc *)q->desc.vaddr;
    for (i = 0; i < q->count; i++) {
        d[i].buf0 = 0;
        d[i].ctrl = htole32(MT_DMA_CTL_DMA_DONE);
        d[i].buf1 = 0;
        d[i].info = 0;
    }
    __sync_synchronize();
    regWrite(q->regbase + MT_DMA_DESC_BASE, (uint32_t)q->desc.paddr);
    regWrite(q->regbase + MT_DMA_RING_SIZE, q->count);
    regWrite(q->regbase + MT_DMA_CPU_IDX, 0);
    regWrite(q->regbase + MT_DMA_DMA_IDX, 0);
    q->prod = 0;
    q->cons = 0;
}

int MtkMwx::
dmaQueueAlloc(MwxDmaQueue *q, uint32_t count, uint32_t regbase)
{
    memset(q, 0, sizeof(*q));
    q->regbase = regbase;
    q->count = count;
    if (!dmaAlloc(&q->desc, (size_t)count * sizeof(struct mtk_mwx_desc), 0x1000)) {
        memset(q, 0, sizeof(*q));
        return ENOMEM;
    }
    dmaQueueReset(q);
    return 0;
}

void MtkMwx::
dmaQueueFree(MwxDmaQueue *q)
{
    dmaFree(&q->desc);
    memset(q, 0, sizeof(*q));
}

/*
 * B7a: fill one RX ring with MT_RX_BUF_SIZE buffers (mwx_queue_fill semantics:
 * leave the last slot empty; prod = count - 1; kick via MT_DMA_CPU_IDX).
 */
bool MtkMwx::
rxFillQueue(MwxDmaQueue *q, MwxDmaBuf *b)
{
    struct mtk_mwx_desc *d;
    uint32_t i;

    if (q->desc.vaddr == NULL || q->count < 2)
        return false;
    if (!dmaAlloc(b, (size_t)q->count * MT_RX_BUF_SIZE, 0x1000))
        return false;
    d = (struct mtk_mwx_desc *)q->desc.vaddr;
    for (i = 0; i + 1 < q->count; i++) {
        d[i].buf0 = (uint32_t)(b->paddr + (uint64_t)i * MT_RX_BUF_SIZE);
        d[i].ctrl = htole32(mtk_rx_desc_ctrl(fHwType, MT_RX_BUF_SIZE));
        d[i].buf1 = 0;
        d[i].info = 0;
    }
    __sync_synchronize();
    q->prod = q->count - 1;
    regWrite(q->regbase + MT_DMA_CPU_IDX, q->prod);
    return true;
}

bool MtkMwx::
rxFillDataQueue()
{
    struct mtk_mwx_desc *d;
    uint32_t i;

    if (fDmaRx.desc.vaddr == NULL || fDmaRx.count < 2)
        return false;
    if (fRxSlots == NULL) {
        fRxSlots = (MwxDmaBuf *)IOMallocZero((size_t)fDmaRx.count * sizeof(MwxDmaBuf));
        if (fRxSlots == NULL)
            return false;
    }
    d = (struct mtk_mwx_desc *)fDmaRx.desc.vaddr;
    /* Allocate ALL ring slots: the reclaim path posts the reserved slot at
     * prod (starting at count-1) on the first completion, so slot count-1
     * must have a buffer too — otherwise cons wraps to count-1, hits a NULL
     * slot, and the data ring stalls permanently after ~1023 descriptors. */
    for (i = 0; i < fDmaRx.count; i++) {
        if (fRxSlots[i].vaddr == NULL) {
            if (!dmaAlloc(&fRxSlots[i], MT_RX_DATA_BUF_SIZE, 0x1000))
                return false;
        }
    }
    for (i = 0; i + 1 < fDmaRx.count; i++) {
        d[i].buf0 = (uint32_t)fRxSlots[i].paddr;
        d[i].ctrl = htole32(mtk_rx_desc_ctrl(fHwType,
                                             MT_RX_DATA_BUF_SIZE));
        d[i].buf1 = 0;
        d[i].info = 0;
    }
    __sync_synchronize();
    fDmaRx.prod = fDmaRx.count - 1;
    regWrite(fDmaRx.regbase + MT_DMA_CPU_IDX, fDmaRx.prod);
    return true;
}

void MtkMwx::
rxDataSlotsFree()
{
    if (fRxSlots != NULL) {
        uint32_t i;
        for (i = 0; i < fDmaRx.count; i++) {
            if (fRxSlots[i].vaddr != NULL)
                dmaFree(&fRxSlots[i]);
        }
        IOFree(fRxSlots, (size_t)fDmaRx.count * sizeof(MwxDmaBuf));
        fRxSlots = NULL;
    }
}

bool MtkMwx::
mwxRxFill()
{
    struct MwxDmaLayout dl = mwxDmaLayout(fHwType);
    uint32_t idx, want;

    if (fRxFilled)
        return true;
    hwProp("MtkRxFill", "probing");
    /* MT7921/7920/7922: RX ring0 (early MCU events) + RX ring4 (MCU-WA after
     * firmware); MT7902: no WA ring, RX ring0 is the 512-entry ring shared
     * by Rx Event and Tx Done (MwxDmaLayout.h). */
    if (!rxFillDataQueue() ||
        !rxFillQueue(&fDmaRxFwdl, &fRxBufFwdl) ||
        (dl.hasMcuWaRing && !rxFillQueue(&fDmaRxMcu, &fRxBufMcu))) {
        rxDataSlotsFree();
        dmaFree(&fRxBufMcu);
        dmaFree(&fRxBufFwdl);
        hwProp("MtkRxFill", "unavailable:alloc");
        MTK_ERR("%s: RX buffer allocation failed\n", __FUNCTION__);
        return false;
    }
    if (dl.hasMcuWaRing) {
        idx = regRead(fDmaRxMcu.regbase + MT_DMA_CPU_IDX);
        want = fDmaRxMcu.prod;
        XYLog("%s: RX filled: rx prod=%u rxmcu prod=%u rxfwdl prod=%u (rxmcu cpu_idx=0x%x)\n",
              __FUNCTION__, fDmaRx.prod, fDmaRxMcu.prod, fDmaRxFwdl.prod, idx);
    } else {
        idx = regRead(fDmaRxFwdl.regbase + MT_DMA_CPU_IDX);
        want = fDmaRxFwdl.prod;
        XYLog("%s: RX filled: rx prod=%u rxfwdl(ring0 shared) prod=%u (cpu_idx=0x%x)\n",
              __FUNCTION__, fDmaRx.prod, fDmaRxFwdl.prod, idx);
    }
    if (idx != want) {
        hwProp("MtkRxFill", "unavailable:verify");
        return false;
    }
    fRxFilled = true;
    hwProp("MtkRxFill", "ok");
    return true;
}

/*
 * B6: allocate the six descriptor rings (TX data/MCU/FWDL, RX data/MCU/FWDL),
 * program their base/size registers, reset the WFDMA engine and enable it
 * with the MT7922 (non-7925) settings from mwx_dma_enable().
 * RX buffer fill + firmware download (B7) come in the next step.
 */
int MtkMwx::
mwxDmaInit()
{
    struct MwxDmaLayout dl = mwxDmaLayout(fHwType);
    uint32_t cfg, base, intrMask;
    char diag[80];
    const uint32_t globits = MT_WFDMA0_GLO_CFG_TX_WB_DDONE |
        MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN | MT_WFDMA0_GLO_CFG_CLK_GAT_DIS |
        MT_WFDMA0_GLO_CFG_OMIT_TX_INFO | MT_WFDMA0_GLO_CFG_DMA_SIZE(3) |
        MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK | MT_WFDMA0_GLO_CFG_RX_WB_DDONE |
        MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
        MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2;

    if (fDmaInited)
        return 0;
    hwProp("MtkDma", "probing");

    if (dmaQueueAlloc(&fDmaTx, dl.txDataCount, MT_TX_DATA_RING_BASE) != 0 ||
        dmaQueueAlloc(&fDmaTxMcu, dl.txMcuCount, dl.txMcuRingBase) != 0 ||
        dmaQueueAlloc(&fDmaTxFwdl, dl.txFwdlCount, MT_TX_FWDL_RING_BASE) != 0 ||
        dmaQueueAlloc(&fDmaRx, dl.rxDataCount, dl.rxDataRingBase) != 0 ||
        (dl.hasMcuWaRing &&
         dmaQueueAlloc(&fDmaRxMcu, dl.rxMcuCount, dl.rxWaRingBase) != 0) ||
        dmaQueueAlloc(&fDmaRxFwdl, dl.rxEventCount, dl.rxEventRingBase) != 0) {
        hwProp("MtkDma", "unavailable:alloc");
        MTK_ERR("%s: DMA ring allocation failed\n", __FUNCTION__);
        mwxDmaTeardown();
        return ENOMEM;
    }

    if (fTxSlots == NULL) {
        fTxSlots = (MwxDmaBuf *)IOMallocZero((size_t)fDmaTx.count * sizeof(MwxDmaBuf));
        if (fTxSlots == NULL) {
            hwProp("MtkDma", "unavailable:txslot");
            mwxDmaTeardown();
            return ENOMEM;
        }
    }
    if (fRxAsmBuf == NULL) {
        fRxAsmBuf = (uint8_t *)IOMallocZero(MT_RX_ASM_MAX);
        if (fRxAsmBuf == NULL) {
            hwProp("MtkDma", "unavailable:rxasm");
            mwxDmaTeardown();
            return ENOMEM;
        }
    }

    /* wfdma reset (mwx_dma_disable(force) part) */
    regRmw(MT_WFDMA0_GLO_CFG, 0, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
           MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
           MT_WFDMA0_GLO_CFG_OMIT_TX_INFO | MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
    regPoll(MT_WFDMA0_GLO_CFG, 0, MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
    /* disable DMASHDL and set bypass (mwx_dma_disable) */
    regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
    regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS, MT_DMASHDL_DMASHDL_BYPASS);
    regRmw(MT_WFDMA0_RST, 0, MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
    regRmw(MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST,
           MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
    IODelay(20);

    /* mwx_dma_reset(1): WFSYS reset after disabling DMA, then program rings */
    if (hwWfsysReset() != 0) {
        hwProp("MtkDma", "unavailable:wfsys-reset");
        MTK_ERR("%s: second WFSYS reset failed\n", __FUNCTION__);
        return EIO;
    }

    /* Linux clears EXT0 TX_DMASHDL_ENABLE and sets SW_CONTROL BYPASS in
     * mt792x_dma_disable() *after* the probe WFSYS reset.  Our WFSYS reset
     * above restores EXT0 bit6=1 and clears SW_CONTROL, so re-apply the
     * disable/bypass here before enabling DMA (verified with MTDM markers:
     * matches Linux state; tx_delay unaffected). */
    regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
    regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS, MT_DMASHDL_DMASHDL_BYPASS);

    /* re-program ring registers after the reset */
    dmaQueueReset(&fDmaTx);
    dmaQueueReset(&fDmaTxMcu);
    dmaQueueReset(&fDmaTxFwdl);
    dmaQueueReset(&fDmaRx);
    if (dl.hasMcuWaRing)
        dmaQueueReset(&fDmaRxMcu);
    dmaQueueReset(&fDmaRxFwdl);

    /* prefetch settings: MT7922/7921/7920 default table vs MT7902
     * (Linux mt792x_dma_prefetch; values pinned by mwx_dmalayout_test). */
    for (uint32_t pi = 0; pi < dl.prefetchCount; pi++) {
        const struct MwxPrefetchEntry *pe = &dl.prefetch[pi];
        uint32_t reg = (pe->isTx ? MT_WFDMA0_TX_RING0_EXT_CTRL :
                        MT_WFDMA0_RX_RING0_EXT_CTRL) + (uint32_t)pe->ring * 4;
        regWrite(reg, ((uint32_t)pe->base << 16) |
                      (uint32_t)(pe->depth ? pe->depth : MWX_PREFETCH_DEPTH));
    }

    regWrite(MT_WFDMA0_RST_DTX_PTR, 0xffffffff);
    if (fHwType == MWX_HW_MT7925)
        regWrite(MWX7925_WFDMA0_RST_DRX_PTR, 0xffffffffu);
    regWrite(MT_WFDMA0_PRI_DLY_INT_CFG0, 0);
    regRmw(MT_WFDMA0_GLO_CFG, globits, globits);
    mtk_mwx_barrier();
    regRmw(MT_WFDMA0_GLO_CFG, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN,
           MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
    hwWfdmaMt7925Extras();
    regRmw(MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT, MT_WFDMA_NEED_REINIT);
    /* enable interrupts for TX/RX rings + MCU command (mwx_dma_enable);
     * MT7902 clears the WM2 RX-done mask bit (Linux irq_map). */
    intrMask = mtk_wfdma_intr_mask(fHwType);
    if (!dl.wm2IrqEnabled)
        intrMask &= ~MT_INT_RX_DONE_WM2;
    regWrite(MT_WFDMA0_HOST_INT_ENA, intrMask);
    regWrite(MT_PCIE_MAC_INT_ENABLE, 0xff);

    /* verify: ring base register reads back and both DMA enables are set */
    cfg = regRead(MT_WFDMA0_GLO_CFG);
    base = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DESC_BASE);
    XYLog("%s: WFDMA0 GLO_CFG=0x%08x tx_ring_base=0x%08x (want 0x%08x) intena=0x%08x\n",
          __FUNCTION__, cfg, base, (uint32_t)fDmaTx.desc.paddr,
          regRead(MT_WFDMA0_HOST_INT_ENA));
    snprintf(diag, sizeof(diag), "0x%08x", cfg); hwProp("MtkDmaCfg", diag);
    snprintf(diag, sizeof(diag), "0x%08x", base); hwProp("MtkDmaTxBase", diag);
    snprintf(diag, sizeof(diag), "0x%08x", regRead(MT_WFDMA0_HOST_INT_ENA)); hwProp("MtkDmaIntEna", diag);
    snprintf(diag, sizeof(diag), "0x%08x", regRead(MT_DMASHDL_SW_CONTROL)); hwProp("MtkDmaSwCtrl", diag);
    snprintf(diag, sizeof(diag), "ext0=%08x sw=%08x",
             (unsigned)regRead(MT_WFDMA0_GLO_CFG_EXT0),
             (unsigned)regRead(MT_DMASHDL_SW_CONTROL));
    hwProp("MtkDmasdInit", diag);
    hwProp("MtkDmaRings", dl.hasMcuWaRing ? "6" : "5");

    if (base != (uint32_t)fDmaTx.desc.paddr ||
        (cfg & (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN)) !=
            (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN)) {
        hwProp("MtkDma", "unavailable:verify");
        MTK_ERR("%s: WFDMA0 verify failed (cfg=0x%08x base=0x%08x)\n", __FUNCTION__, cfg, base);
        mwxDmaTeardown();
        return EIO;
    }

    fDmaInited = true;
    hwProp("MtkDma", "ok");
    return 0;
}

void MtkMwx::
mwxDmaTeardown()
{
    if (fHwMapped && fDmaInited) {
        regRmw(MT_WFDMA0_GLO_CFG, 0, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
               MT_WFDMA0_GLO_CFG_OMIT_TX_INFO | MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
        regPoll(MT_WFDMA0_GLO_CFG, 0, MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
    }
    if (fTxSlots != NULL) {
        uint32_t i;
        for (i = 0; i < fDmaTx.count; i++) {
            if (fTxSlots[i].vaddr != NULL)
                dmaFree(&fTxSlots[i]);
        }
        IOFree(fTxSlots, (size_t)fDmaTx.count * sizeof(MwxDmaBuf));
        fTxSlots = NULL;
    }
    dmaQueueFree(&fDmaTx);
    dmaQueueFree(&fDmaTxMcu);
    dmaQueueFree(&fDmaTxFwdl);
    dmaFree(&fRxBufMcu);
    dmaFree(&fRxBufFwdl);
    rxDataSlotsFree();
    if (fRxAsmBuf != NULL) {
        IOFree(fRxAsmBuf, MT_RX_ASM_MAX);
        fRxAsmBuf = NULL;
    }
    fRxAsmLen = fRxAsmFrags = 0;
    fRxFilled = false;
    dmaQueueFree(&fDmaRx);
    dmaQueueFree(&fDmaRxMcu);
    dmaQueueFree(&fDmaRxFwdl);
    fDmaInited = false;
}

/* P5 sleep/wake: refill a RX ring reusing its existing DMA buffer (for the
 * small MCU/FWDL rings) without reallocating. */
bool MtkMwx::
rxRefillSimple(MwxDmaQueue *q, MwxDmaBuf *b)
{
    struct mtk_mwx_desc *d;
    uint32_t i;

    if (q == NULL || b == NULL || q->desc.vaddr == NULL || b->vaddr == NULL ||
        q->count < 2)
        return false;
    d = (struct mtk_mwx_desc *)q->desc.vaddr;
    for (i = 0; i + 1 < q->count; i++) {
        d[i].buf0 = (uint32_t)(b->paddr + (uint64_t)i * MT_RX_BUF_SIZE);
        d[i].ctrl = htole32(mtk_rx_desc_ctrl(fHwType, MT_RX_BUF_SIZE));
        d[i].buf1 = 0;
        d[i].info = 0;
    }
    __sync_synchronize();
    q->prod = q->count - 1;
    q->cons = 0;
    regWrite(q->regbase + MT_DMA_CPU_IDX, q->prod);
    return true;
}

/*
 * P5 sleep/wake: reinitialize WFDMA rings after resume (OpenBSD
 * mwx_dma_reset(0) / Linux mt792x_wpdma_reinit_cond + dma_enable):
 * disable DMA, reset all queues, refill RX rings (reusing buffers), then
 * re-enable DMA/interrupts and MCU wake path.
 */
int MtkMwx::
mwxDmaResume()
{
    struct MwxDmaLayout dl = mwxDmaLayout(fHwType);
    uint32_t cfg, base, intrMask;
    char diag[96];
    const uint32_t globits = MT_WFDMA0_GLO_CFG_TX_WB_DDONE |
        MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN | MT_WFDMA0_GLO_CFG_CLK_GAT_DIS |
        MT_WFDMA0_GLO_CFG_OMIT_TX_INFO | MT_WFDMA0_GLO_CFG_DMA_SIZE(3) |
        MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK | MT_WFDMA0_GLO_CFG_RX_WB_DDONE |
        MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
        MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2;

    if (!fDmaInited || !fHwMapped || !fRxFilled ||
        fRxBufFwdl.vaddr == NULL ||
        (dl.hasMcuWaRing && fRxBufMcu.vaddr == NULL))
        return EIO;

    /* disable WFDMA0 TX/RX DMA and DMASHDL (mwx_dma_disable, no reset) */
    regRmw(MT_WFDMA0_GLO_CFG, 0,
           MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
           MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
           MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
           MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
    (void)regPoll(MT_WFDMA0_GLO_CFG, 0,
                  MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY,
                  100);
    regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
    regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS,
           MT_DMASHDL_DMASHDL_BYPASS);

    /* reset ring descriptors/indices and refill RX rings */
    dmaQueueReset(&fDmaTx);
    dmaQueueReset(&fDmaTxMcu);
    dmaQueueReset(&fDmaTxFwdl);
    dmaQueueReset(&fDmaRx);
    if (dl.hasMcuWaRing)
        dmaQueueReset(&fDmaRxMcu);
    dmaQueueReset(&fDmaRxFwdl);
    fTxInProgress = 0;
    fTxOrphanN = 0;
    if ((dl.hasMcuWaRing && !rxRefillSimple(&fDmaRxMcu, &fRxBufMcu)) ||
        !rxRefillSimple(&fDmaRxFwdl, &fRxBufFwdl))
        return EIO;
    if (!rxFillDataQueue())
        return EIO;
    fRxFilled = true;

    /* prefetch settings: default table vs MT7902 (MwxDmaLayout.h) */
    for (uint32_t pi = 0; pi < dl.prefetchCount; pi++) {
        const struct MwxPrefetchEntry *pe = &dl.prefetch[pi];
        uint32_t reg = (pe->isTx ? MT_WFDMA0_TX_RING0_EXT_CTRL :
                        MT_WFDMA0_RX_RING0_EXT_CTRL) + (uint32_t)pe->ring * 4;
        regWrite(reg, ((uint32_t)pe->base << 16) |
                      (uint32_t)(pe->depth ? pe->depth : MWX_PREFETCH_DEPTH));
    }

    regWrite(MT_WFDMA0_RST_DTX_PTR, 0xffffffff);
    if (fHwType == MWX_HW_MT7925)
        regWrite(MWX7925_WFDMA0_RST_DRX_PTR, 0xffffffffu);
    regWrite(MT_WFDMA0_PRI_DLY_INT_CFG0, 0);
    regRmw(MT_WFDMA0_GLO_CFG, globits, globits);
    mtk_mwx_barrier();
    regRmw(MT_WFDMA0_GLO_CFG, MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN,
           MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
    hwWfdmaMt7925Extras();
    regRmw(MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT, MT_WFDMA_NEED_REINIT);
    intrMask = mtk_wfdma_intr_mask(fHwType);
    if (!dl.wm2IrqEnabled)
        intrMask &= ~MT_INT_RX_DONE_WM2;
    regWrite(MT_WFDMA0_HOST_INT_ENA, intrMask);
    regWrite(MT_PCIE_MAC_INT_ENABLE, 0xff);
    regRmw(MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE,
           MT_MCU_CMD_WAKE_RX_PCIE);

    cfg = regRead(MT_WFDMA0_GLO_CFG);
    base = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DESC_BASE);
    snprintf(diag, sizeof(diag), "cfg=%08x base=%08x", cfg, base);
    hwProp("MtkDmaResume", diag);
    if (base != (uint32_t)fDmaTx.desc.paddr ||
        (cfg & (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN)) !=
            (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN))
        return EIO;
    return 0;
}

/* P5 sleep/wake: suspend sequence before PCI D3 (Linux mt7921_pci_suspend /
 * OpenBSD mwx_activate QUIESCE): hif_suspend(1) -> deep_sleep(1) -> stop
 * WFDMA/IRQ -> hand firmware ownership (MT_CONN_ON_LPCTL SET_OWN). */
int MtkMwx::
hwSuspend()
{
    int rv_hif, rv_ds, rv_dma, rv_fw, rv_drv = 0;
    char dg[128];

    if (!fAttached || !fHwMapped || !fFwLoaded || fMcuCoredump > 0 || fSuspended)
        return 0;
    if (fHwType == MWX_HW_MT7925) {
        /* P10-4e/4x: Linux mt7925_pci_suspend order: drv_pmctrl (claim
         * ownership) -> deep_sleep(true) -> hif_suspend(true, no wait) ->
         * wait for the unsolicited HIF_CTRL idle event (up to 200 ms; Linux
         * waits 3 s) before tearing down DMA. */
        bool oldInject = fInjectRx;
        fInjectRx = false;
        fMt7925HifIdle = 0;
        fMt7925HifResumed = 0;
        rv_drv = mcuDrvPmctrl();
        rv_ds = mcuSetDeepSleep(1);
        rv_hif = mcuSetHifSuspend(1, 0);
        for (int i = 0; i < 200 && !fMt7925HifIdle; i++) {
            (void)mcuPollRx();
            IODelay(1000);
        }
        fInjectRx = oldInject;
    } else {
        rv_hif = mcuSetHifSuspend(1);
        rv_ds = mcuSetDeepSleep(1);
    }
    regRmw(MT_WFDMA0_GLO_CFG, 0,
           MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
           MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
           MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
           MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
    rv_dma = regPoll(MT_WFDMA0_GLO_CFG, 0,
                     MT_WFDMA0_GLO_CFG_TX_DMA_BUSY |
                     MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
    regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
    regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS,
           MT_DMASHDL_DMASHDL_BYPASS);
    regWrite(MT_WFDMA0_HOST_INT_ENA, 0);
    regWrite(MT_PCIE_MAC_INT_ENABLE, 0);
    rv_fw = mcuFwPmctrl();
    fSuspended = 1;
    if (fHwType == MWX_HW_MT7925)
        snprintf(dg, sizeof(dg),
                 "drv=%d hif=%d ds=%d dma=%d fw=%d idle=%u ev=%u",
                 rv_drv, rv_hif, rv_ds, rv_dma, rv_fw,
                 (unsigned)fMt7925HifIdle, (unsigned)fMt7925HifEvents);
    else
        snprintf(dg, sizeof(dg), "hif=%d ds=%d dma=%d fw=%d",
                 rv_hif, rv_ds, rv_dma, rv_fw);
    hwProp("MtkPmSuspend", dg);
    return rv_fw;
}

/* P5 sleep/wake: re-assert PCI memory space + bus master after wake in case
 * the PCI config state was not fully restored (D3hot exit). */
void MtkMwx::
pciEnsureAttachment()
{
    UInt16 cmd, want;
    char dg[80];

    if (fPciDev == NULL)
        return;
    cmd = fPciDev->configRead16(kIOPCIConfigCommand);
    want = cmd | kIOPCICommandBusMaster | kIOPCICommandMemorySpace |
           kIOPCICommandMemWrInvalidate;
    if (want != cmd)
        fPciDev->configWrite16(kIOPCIConfigCommand, want);
    snprintf(dg, sizeof(dg), "pre=%04x post=%04x",
             (unsigned)cmd, (unsigned)want);
    hwProp("MtkPciCmd", dg);
}

/* P5 sleep/wake: resume sequence (Linux mt7921_pci_resume / OpenBSD
 * mwx_activate WAKEUP): take ownership back (drv_pmctrl), reinit WFDMA
 * rings, then clear hif_suspend/deep_sleep so MCU commands work again. */
int MtkMwx::
hwResume()
{
    int rv_drv, rv_dma, rv_ds, rv_hif;
    char dg[160];

    if (!fAttached || !fHwMapped || !fFwLoaded || !fSuspended)
        return 0;
    pciEnsureAttachment();
    memset(fMcuWaitCmd, 0, sizeof(fMcuWaitCmd));
    memset(fMcuWaitDone, 0, sizeof(fMcuWaitDone));
    memset(fMcuWaitErr, 0, sizeof(fMcuWaitErr));
    memset(fMcuWaitRspLen, 0, sizeof(fMcuWaitRspLen));
    rv_drv = mcuDrvPmctrl();
    rv_dma = rv_ds = rv_hif = -1;
    if (rv_drv == 0) {
        rv_dma = mwxDmaResume();
        regRmw(MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE,
               MT_MCU_CMD_WAKE_RX_PCIE);
        /* P5 wake: ack stale WFDMA/MCU_CMD status left by the sleep
         * transition (Linux mt792x_irq_tasklet does this on MT_INT_MCU_CMD)
         * and allow firmware to finish waking from deep sleep before the
         * synchronous HIF_CTRL(hif_suspend=0) wait; retry a couple of times
         * rather than immediately falling back to a full firmware reload. */
        pollIrqAck();
        if (fHwType == MWX_HW_MT7925) {
            /* P10-4e/4x: Linux resume order: hif_suspend(false, no wait) ->
             * wait for the unsolicited HIF_CTRL resume event (up to 200 ms)
             * -> deep_sleep(false). */
            bool oldInject = fInjectRx;
            fInjectRx = false;
            fMt7925HifIdle = 0;
            fMt7925HifResumed = 0;
            rv_hif = mcuSetHifSuspend(0, 0);
            for (int i = 0; i < 200 && !fMt7925HifResumed; i++) {
                (void)mcuPollRx();
                IODelay(1000);
            }
            rv_ds = mcuSetDeepSleep(0);
            fInjectRx = oldInject;
        } else {
            rv_ds = mcuSetDeepSleep(0);
            IOSleep(5);
            /* Single short liveness probe: if firmware survived D3hot the UNI
             * response arrives within a few ms; if the chip lost firmware in
             * D3cold (observed on this platform: hif=60 after 3 s, two retries
             * also time out) fail fast and go straight to hwReinitFull instead
             * of adding ~9 s to the wake reconnect. */
            rv_hif = mcuSetHifSuspend(0, 400);
        }
        if (rv_hif == 0 && rv_ds == 0)
            hwIntMask();
    }
    if (rv_drv != 0 || rv_dma != 0 || rv_ds != 0 || rv_hif != 0) {
        /* Fall back to a full hardware/firmware re-initialization (same
         * sequence as attach) if the suspend/resume handshake or WFDMA
         * rebuild failed. */
        int rri = hwReinitFull();
        snprintf(dg, sizeof(dg),
                 "drv=%d dma=%d ds=%d hif=%d reinit=%d",
                 rv_drv, rv_dma, rv_ds, rv_hif, rri);
        hwProp("MtkPmResume", dg);
        XYLog("%s: %s\n", __FUNCTION__, dg);
        return rri;
    }
    fSuspended = 0;
    if (fHwType == MWX_HW_MT7925)
        snprintf(dg, sizeof(dg), "drv=%d dma=%d ds=%d hif=%d resumed=%u ev=%u",
                 rv_drv, rv_dma, rv_ds, rv_hif,
                 (unsigned)fMt7925HifResumed, (unsigned)fMt7925HifEvents);
    else
        snprintf(dg, sizeof(dg), "drv=%d dma=%d ds=%d hif=%d",
                 rv_drv, rv_dma, rv_ds, rv_hif);
    hwProp("MtkPmResume", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
    return 0;
}

/*
 * P5 sleep/wake fallback: full hardware + firmware re-initialization after a
 * failed resume handshake (mirrors the attach bring-up sequence: WFSYS reset
 * -> DMA rings -> RX fill -> firmware download -> NIC cap/MAC init -> preinit).
 */
int MtkMwx::
hwReinitFull()
{
    char dg[160];
    int rv;

    if (!fHwMapped || fIc == NULL) {
        hwProp("MtkPmReinit", "no-hw");
        return EIO;
    }
    XYLog("%s: full hw reinit after wake\n", __FUNCTION__);
    hwProp("MtkPmReinit", "start");
    pciEnsureAttachment();
    if (fHwType == MWX_HW_MT7925)
        (void)mcuDrvPmctrl();   /* P10-4e: reclaim ownership before reset */
    memset(fMcuWaitCmd, 0, sizeof(fMcuWaitCmd));
    memset(fMcuWaitDone, 0, sizeof(fMcuWaitDone));
    memset(fMcuWaitErr, 0, sizeof(fMcuWaitErr));
    memset(fMcuWaitRspLen, 0, sizeof(fMcuWaitRspLen));
    memset(fMcuLastRsp, 0, sizeof(fMcuLastRsp));
    fMcuLastRspLen = 0;
    fMcuSeq = 0;
    fMcuCoredump = 0;
    fInjectRx = false;
    if (fDmaInited)
        mwxDmaTeardown();
    if (hwWfsysReset() != 0) {
        hwProp("MtkPmReinit", "wfsys-reset");
        return EIO;
    }
    hwIntMask();
    if (mwxDmaInit() != 0) {
        hwProp("MtkPmReinit", "dma-init");
        return EIO;
    }
    if (!mwxRxFill()) {
        hwProp("MtkPmReinit", "rx-fill");
        return EIO;
    }
    regWrite(MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE);
    fFwLoaded = false;
    fCurChanValid = false;
    rv = mwxLoadFirmware();
    if (rv != 0) {
        hwProp("MtkPmReinit", "fw-load");
        return EIO;
    }
    (void)mcuGetNicCapability();
    (void)mcuFwLog2Host(1);
    (void)mcuSetEeprom();
    if (fHwType == MWX_HW_MT7925) {
        fMt7925BringupOnly = false;
        fMt7925ScanActive = false;
        fMt7925ScanDone = false;
        fMt7925AmsduActive = false;
        fMt7925AmsduLen = 0;
        fMt7925AmsduTick = 0;
        fMt7925HifIdle = 0;
        fMt7925HifResumed = 0;
        fMt7925PreInitOk = (mwx7925PreInit(fIc) == 0);
        fScanReady = fMt7925PreInitOk;
        hwProp("MtkMt7925Bringup",
               fScanReady ? "ok (reinit fw+niccap+preinit; scanReady=1)" :
                            "unavailable (reinit preinit; scanReady=0)");
    } else {
        (void)hwMacInit();
        (void)mcuSetDeepSleep(1);
        (void)mcuSetDeepSleep(0);
        (void)mcuSetMacEnable(0, 1);
        (void)mcuSetChannelDomain(fIc);
        (void)mcuSetRateTxpower();
        {
            int rvad = mcuUniAddDev(true);
            int rvtx = mcuSetEdca(fIc);
            const uint32_t relax = mtkRfcrRelaxMask();

            regRmw(MT_WF_RFCR(0), 0, relax);
            regRmw(MT_WF_RFCR(1), 0, relax);
            fScanReady = (rvad == 0 && rvtx == 0);
        }
    }
    {
        uint32_t is = regRead(MT_WFDMA0_HOST_INT_STA);
        uint32_t mc = regRead(MT_MCU_CMD);

        fLastHostIntSta = is;
        fLastMcuCmd = mc;
        if (mc)
            regWrite(MT_MCU_CMD, mc);
        if (is)
            regWrite(MT_WFDMA0_HOST_INT_STA, is);
        hwIntMask();
    }
    fStaAdded = false;
    fKeyPairValid = false;
    fKeyGroupValid = false;
    fTxBaPortSeen = 0;
    memset(fTxBaActive, 0, sizeof(fTxBaActive));
    fAuthTestDone = false;
    fAuthTestTries = 0;
    fAuthRetryTick = 0;
    fReconnecting = true;
    fTxInProgress = 0;
    fFwLoaded = true;
    fSuspended = 0;
    fMcuTimeoutStreak = 0;
    fCrashPending = false;
    fCrashReported = false;
    snprintf(dg, sizeof(dg), "ok scanReady=%d",
             fScanReady ? 1 : 0);
    hwProp("MtkPmReinit", dg);
    XYLog("%s: done scanReady=%d\n", __FUNCTION__, fScanReady ? 1 : 0);
    return fScanReady ? 0 : EIO;
}

/* Expose hwProbe state on the controller so it is visible without root dmesg. */
#ifndef MTK_DIAG
/* Release keeps only a small set of boot/health properties; every verbose
 * Mtk* diagnostic property is Debug-only (see docs/DEBUG-RELEASE-BUILD.md). */
static bool
mtkReleasePropAllowed(const char *key)
{
    static const char *const allowed[] = {
        "MtkBuild", "MtkInterface", "MtkHwType", "MtkChipId", "MtkHwRev",
        "MtkHwProbe", "MtkFw", "MtkFwSel", "MtkMac", "MtkWfsysRst",
        "MtkDma", "MtkRxFill", "MtkNicCap", "MtkStaState", "MtkWpa",
        "MtkCrashDiag", "MtkPmReinit",
    };
    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strcmp(key, allowed[i]) == 0)
            return true;
    }
    return false;
}
#endif

void MtkMwx::
hwProp(const char *key, const char *val)
{
#ifndef MTK_DIAG
    if (key == NULL || !mtkReleasePropAllowed(key))
        return;
#endif
    IOService *svc = getController();
    if (svc != NULL && val != NULL)
        svc->setProperty(key, val);
}

void MtkMwx::
noteEvent(const char *fmt, ...)
{
#ifdef MTK_DIAG
    char body[72];
    va_list ap;
    uint64_t ns = 0;
    uint32_t idx;

    if (fmt == NULL)
        return;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    idx = fEvtRingIdx;
    fEvtRingIdx = idx + 1;
    snprintf(fEvtRing[idx % 192], sizeof(fEvtRing[0]), "%llu %s",
             (unsigned long long)(ns / 1000000ULL), body);
#else
    (void)fmt;
#endif
}

void MtkMwx::
hwTeardown()
{
    if (fMt7925Clc != NULL) {
        ::free(fMt7925Clc);
        fMt7925Clc = NULL;
        fMt7925ClcLen = 0;
    }
    {
        uint32_t oi;
        for (oi = 0; oi < fTxOrphanN && oi < sizeof(fTxOrphan) / sizeof(fTxOrphan[0]); oi++) {
            if (fTxOrphan[oi].vaddr != NULL)
                dmaFree(&fTxOrphan[oi]);
            memset(&fTxOrphan[oi], 0, sizeof(fTxOrphan[oi]));
        }
        fTxOrphanN = 0;
    }
    mwxDmaTeardown();
    if (fBarMap != NULL) {
        fBarMap->release();
        fBarMap = NULL;
    }
    fBarHandle = NULL;
    fBarSize = 0;
    fHwMapped = false;
}

/* PCIe capability discovery + config save/restore + low-level function reset
 * helpers used as a last-resort recovery when the Wi-Fi MCU is left hung
 * (e.g. after a firmware coredump) across warm reboots so the normal LPCTL
 * firmware/driver ownership handshake no longer completes. */
static uint8_t
mtk_pci_find_cap(IOPCIDevice *dev, uint8_t id)
{
    uint16_t status = dev->configRead16(0x06);
    uint8_t ptr;
    int guard = 0;

    if (!(status & 0x10))
        return 0;
    ptr = dev->configRead8(0x34) & 0xfc;
    while (ptr >= 0x40 && guard++ < 48) {
        uint8_t cid = dev->configRead8(ptr);
        if (cid == id)
            return ptr;
        ptr = dev->configRead8((uint8_t)(ptr + 1)) & 0xfc;
    }
    return 0;
}

/* Disable PCIe ASPM (L0s/L1) on the endpoint and its upstream bridge.
 * Linux mt76_pci_disable_aspm(): ASPM L1 is a documented cause of ~100 ms
 * ping spikes and unreliable WFDMA register access on MT7921/MT7922. */
static bool
mtk_pci_disable_aspm(IOPCIDevice *dev, uint32_t *depth, uint32_t *ep_before,
                     uint32_t *ep_after, uint32_t *par_before, uint32_t *par_after)
{
    IOPCIDevice *parent = NULL;
    IORegistryEntry *e = dev;
    IOPCIDevice *br;
    uint8_t epcap, parcap = 0;
    uint16_t ep_lnk, par_lnk = 0;
    int i;

    *depth = 0;
    *par_before = 0;
    *par_after = 0;
    epcap = mtk_pci_find_cap(dev, 0x10);
    if (epcap == 0)
        return false;
    ep_lnk = dev->configRead16((UInt8)(epcap + 0x10));
    *ep_before = ep_lnk;
    *ep_after = ep_lnk;
    for (i = 0; i < 12; i++) {
        e = e->getParentEntry(gIOServicePlane);
        if (e == NULL)
            break;
        br = OSDynamicCast(IOPCIDevice, e);
        if (br == NULL)
            continue;
        if ((br->configRead8(0x0e) & 0x7f) != 1)
            continue;
        parent = br;
        *depth = (uint32_t)i;
        break;
    }
    if (parent != NULL) {
        parcap = mtk_pci_find_cap(parent, 0x10);
        if (parcap != 0) {
            par_lnk = parent->configRead16((UInt8)(parcap + 0x10));
            *par_before = par_lnk;
            *par_after = par_lnk;
        }
    }
    if ((ep_lnk & 3) == 0 && (parcap == 0 || (par_lnk & 3) == 0))
        return true;    /* already disabled */
    /* Downstream component first, then upstream (same order as Linux). */
    if (ep_lnk & 3)
        dev->configWrite16((UInt8)(epcap + 0x10), (UInt16)(ep_lnk & ~3u));
    if (parent != NULL && parcap != 0 && (par_lnk & 3))
        parent->configWrite16((UInt8)(parcap + 0x10), (UInt16)(par_lnk & ~3u));
    IODelay(1 * 1000);
    *ep_after = dev->configRead16((UInt8)(epcap + 0x10));
    if (parent != NULL && parcap != 0)
        *par_after = parent->configRead16((UInt8)(parcap + 0x10));
    return true;
}

static void
mtk_pci_save_cfg(IOPCIDevice *dev, uint32_t cfg[16])
{
    int i;
    for (i = 0; i < 16; i++)
        cfg[i] = dev->configRead32((UInt8)(i * 4));
}

static void
mtk_pci_restore_cfg(IOPCIDevice *dev, const uint32_t cfg[16])
{
    int i;
    UInt16 cmd = (UInt16)(cfg[1] & 0xffff);

    /* Disable memory decode while restoring the BARs, then re-enable the
     * saved command register (memory decode + bus master). */
    dev->configWrite16(0x04, (UInt16)(cmd & ~0x0003u));
    dev->configWrite32(0x0c, cfg[3]);
    for (i = 4; i <= 9; i++)
        dev->configWrite32((UInt8)(i * 4), cfg[i]);
    dev->configWrite32(0x2c, cfg[11]);
    dev->configWrite32(0x3c, cfg[15]);
    IODelay(1 * 1000);
    dev->configWrite16(0x04, cmd);
}

/* D3hot -> D0 transition via PM capability (internal function reset). */
static bool
mtk_pci_pm_reset(IOPCIDevice *dev, uint16_t *before, uint16_t *after)
{
    uint8_t cap = mtk_pci_find_cap(dev, 0x01);
    uint16_t cs;

    if (cap == 0)
        return false;
    cs = dev->configRead16((UInt8)(cap + 4));
    *before = cs;
    dev->configWrite16((UInt8)(cap + 4), (UInt16)((cs & ~3u) | 3u));
    IODelay(10 * 1000);
    dev->configWrite16((UInt8)(cap + 4), (UInt16)(cs & ~3u));
    IODelay(100 * 1000);
    *after = dev->configRead16((UInt8)(cap + 4));
    return true;
}

/* PCIe Function Level Reset (only if DevCap2.FLR capable). */
static bool
mtk_pci_flr_reset(IOPCIDevice *dev, uint32_t *devcap2, uint16_t *devctl2)
{
    uint8_t cap = mtk_pci_find_cap(dev, 0x10);
    uint32_t dc2;
    uint16_t dc2c;

    if (cap == 0)
        return false;
    dc2 = dev->configRead32((UInt8)(cap + 0x24));
    *devcap2 = dc2;
    if (!(dc2 & (1u << 28)))
        return false;
    dc2c = dev->configRead16((UInt8)(cap + 0x28));
    *devctl2 = dc2c;
    dev->configWrite16((UInt8)(cap + 0x28), (UInt16)(dc2c | (1u << 15)));
    IODelay(100 * 1000);
    return true;
}

/* PCIe secondary bus reset on the parent root port / bridge.  This asserts
 * the downstream slot reset and fully resets the Wi-Fi chip (including a
 * hung MCU) when neither WFSYS register reset nor FLR is effective. */
static bool
mtk_pci_bridge_reset(IOPCIDevice *dev, uint16_t *bctl, uint32_t *depth,
                     uint16_t *bc_assert, uint16_t *bc_release)
{
    IORegistryEntry *e = dev;
    int i;

    for (i = 0; i < 12; i++) {
        e = e->getParentEntry(gIOServicePlane);
        if (e == NULL)
            break;
        IOPCIDevice *br = OSDynamicCast(IOPCIDevice, e);
        if (br == NULL)
            continue;
        if ((br->configRead8(0x0e) & 0x7f) != 1)
            continue;       /* not a PCI-to-PCI bridge */
        {
            uint16_t bc = br->configRead16(0x3e);
            *bctl = bc;
            *depth = (uint32_t)i;
            br->configWrite16(0x3e, (UInt16)(bc | 0x40));
            IODelay(20 * 1000);
            *bc_assert = br->configRead16(0x3e);
            br->configWrite16(0x3e, bc);
            IODelay(5 * 1000);
            *bc_release = br->configRead16(0x3e);
            IODelay(300 * 1000);
        }
        return true;
    }
    return false;
}

/* PCIe slot power controller cycle on the parent root port (if present):
 * toggles Slot Control.Power Controller Control (bit 10) off then on, which
 * may actually remove/restore power to the M.2 Wi-Fi slot and reset the chip. */
static bool
mtk_pci_slot_power_cycle(IOPCIDevice *dev, uint32_t *scap, uint16_t *sctl0,
                         uint16_t *sctl_a, uint16_t *sctl1, uint32_t *depth,
                         uint32_t *capseen)
{
    IORegistryEntry *e = dev;
    int i;

    for (i = 0; i < 12; i++) {
        e = e->getParentEntry(gIOServicePlane);
        if (e == NULL)
            break;
        IOPCIDevice *br = OSDynamicCast(IOPCIDevice, e);
        if (br == NULL)
            continue;
        if ((br->configRead8(0x0e) & 0x7f) != 1)
            continue;
        {
            uint8_t cap = mtk_pci_find_cap(br, 0x10);
            uint32_t sc;
            uint16_t ct;
            *depth = (uint32_t)i;
            *capseen = cap;
            if (cap == 0)
                return false;
            sc = br->configRead32((UInt8)(cap + 0x14));
            ct = br->configRead16((UInt8)(cap + 0x18));
            *scap = sc;
            *sctl0 = ct;
            if (!(sc & (1u << 5)))      /* Power Controller Present */
                return false;
            br->configWrite16((UInt8)(cap + 0x18), (UInt16)(ct | (1u << 10)));
            IODelay(200 * 1000);
            *sctl_a = br->configRead16((UInt8)(cap + 0x18));
            br->configWrite16((UInt8)(cap + 0x18), (UInt16)(ct & ~(1u << 10)));
            IODelay(500 * 1000);
            *sctl1 = br->configRead16((UInt8)(cap + 0x18));
        }
        return true;
    }
    return false;
}

/* ACPI-side reset/power-cycle helpers: evaluate _PR3 power resources or _RST
 * on the PCI device / its root port ACPI companion. */
static bool
mtk_str_contains(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0)
        return true;
    for (; *hay != '\0'; hay++) {
        if (strncmp(hay, needle, nl) == 0)
            return true;
    }
    return false;
}

/* The SDK's OSDynamicCast(IOACPIPlatformDevice, obj) fails against the
 * runtime class in AppleACPIPlatform (metaClass symbol mismatch), so match
 * by class name and use the object pointer directly (class ABI from the
 * same macOS SDK). */
static IOACPIPlatformDevice *
mtk_acpi_obj_cast(OSObject *o)
{
    const OSMetaClass *mc;

    if (o == NULL)
        return NULL;
    mc = o->getMetaClass();
    if (mc == NULL)
        return NULL;
    if (strcmp(mc->getClassName(), "IOACPIPlatformDevice") != 0)
        return NULL;
    return (IOACPIPlatformDevice *)o;
}

static OSArray *
mtk_osarray_cast(OSObject *o)
{
    const OSMetaClass *mc;

    if (o == NULL)
        return NULL;
    mc = o->getMetaClass();
    if (mc == NULL)
        return NULL;
    if (strcmp(mc->getClassName(), "OSArray") != 0)
        return NULL;
    return (OSArray *)o;
}

static IOACPIPlatformDevice *
mtk_acpi_dev(IORegistryEntry *dev)
{
    OSObject *o;
    IOACPIPlatformDevice *ad;
    OSString *s;
    IORegistryEntry *e;
    const char *p;
    char needle[96];

    if (dev == NULL)
        return NULL;
    ad = NULL;
    /* IOPCIDevice stores the ACPI companion in "acpi-device" (ioreg shows
     * it as non-serializable); try it first, then path lookup variants. */
    o = dev->getProperty("acpi-device");
    ad = mtk_acpi_obj_cast(o);
    if (ad != NULL) {
        ad->retain();
        return ad;
    }
    s = OSDynamicCast(OSString, dev->getProperty("acpi-path"));
    if (s == NULL)
        return NULL;
    p = s->getCStringNoCopy();
    if (strncmp(p, "IOACPIPlane:", 12) == 0)
        p += 12;
    e = NULL;
    if (p[0] == '/')
        e = IORegistryEntry::fromPath(p + 1, gIOACPIPlane);
    if (e == NULL)
        e = IORegistryEntry::fromPath(p, gIOACPIPlane);
    if (e == NULL)
        e = IORegistryEntry::fromPath(s->getCStringNoCopy(), NULL);
    if (e != NULL) {
        ad = mtk_acpi_obj_cast(e);
        if (ad != NULL)
            ad->retain();
        e->release();
        if (ad != NULL)
            return ad;
    }
    /* Fallback: iterate the ACPI plane and match the last two path
     * components (e.g. "RP04@1c0003/PXSX@0"). */
    needle[0] = '\0';
    {
        const char *l1 = strrchr(p, '/');
        if (l1 != NULL && l1 != p) {
            const char *q = l1 - 1;
            while (q > p && *q != '/')
                q--;
            if (*q == '/') {
                size_t n = (size_t)((p + strlen(p)) - (q + 1));
                if (n < sizeof(needle)) {
                    memcpy(needle, q + 1, n);
                    needle[n] = '\0';
                }
            }
        }
    }
    if (needle[0] != '\0') {
        IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
        IORegistryIterator *it = root ?
            IORegistryIterator::iterateOver(root, gIOACPIPlane,
                                           kIORegistryIterateRecursively) : NULL;
        if (it != NULL) {
            IORegistryEntry *ent;
            char buf[256];
            while ((ent = it->getNextObject()) != NULL) {
                IOACPIPlatformDevice *a = mtk_acpi_obj_cast(ent);
                int len = sizeof(buf);
                if (a == NULL)
                    continue;
                buf[0] = '\0';
                if (a->getPath(buf, &len, gIOACPIPlane) &&
                    mtk_str_contains(buf, needle)) {
                    a->retain();
                    ad = a;
                    break;
                }
            }
            it->release();
            if (ad != NULL)
                return ad;
        }
    }
    return NULL;    /* caller releases via release() */
}

static void
mtk_acpi_try_reset(IOPCIDevice *device, char *diag, size_t dsz)
{
    IOACPIPlatformDevice *ad = mtk_acpi_dev(device);
    IOACPIPlatformDevice *brdev = NULL;
    IORegistryEntry *e = device;
    int i;

    diag[0] = '\0';
    if (ad == NULL) {
        OSObject *o = device->getProperty("acpi-device");
        OSString *ps = OSDynamicCast(OSString, device->getProperty("acpi-path"));
        const char *ocls = o ? o->getMetaClass()->getClassName() : "-";
        const char *pcls = ps ? "OSString" : "other";
        snprintf(diag, dsz, "acpi=none(prop=%s,path=%s,pathval=%s)",
                 ocls, pcls, ps ? ps->getCStringNoCopy() : "-");
        return;
    }
    snprintf(diag, dsz, "acpi=dev rst=%d pr3=%d ps3=%d ps0=%d",
             ad->validateObject("_RST") == kIOReturnSuccess,
             ad->validateObject("_PR3") == kIOReturnSuccess,
             ad->validateObject("_PS3") == kIOReturnSuccess,
             ad->validateObject("_PS0") == kIOReturnSuccess);

    /* Try _PR3 list: call _OFF then _ON on each listed power resource. */
    if (ad->validateObject("_PR3") == kIOReturnSuccess) {
        OSObject *res = NULL;
        if (ad->evaluateObject("_PR3", &res) == kIOReturnSuccess && res != NULL) {
            OSArray *arr = mtk_osarray_cast(res);
            if (arr != NULL) {
                unsigned int cnt = arr->getCount(), k, offok = 0, onok = 0;
                for (k = 0; k < cnt && k < 8; k++) {
                    IOACPIPlatformDevice *pr =
                        mtk_acpi_obj_cast(arr->getObject(k));
                    if (pr != NULL &&
                        pr->evaluateObject("_OFF") == kIOReturnSuccess)
                        offok++;
                }
                if (offok > 0) {
                    IODelay(200 * 1000);
                    for (k = 0; k < cnt && k < 8; k++) {
                        IOACPIPlatformDevice *pr =
                            mtk_acpi_obj_cast(arr->getObject(k));
                        if (pr != NULL &&
                            pr->evaluateObject("_ON") == kIOReturnSuccess)
                            onok++;
                    }
                    IODelay(200 * 1000);
                }
                {
                    char tmp[64];
                    snprintf(tmp, sizeof(tmp), " pr3n=%u off=%u on=%u",
                             cnt, offok, onok);
                    strlcat(diag, tmp, dsz);
                }
            }
            res->release();
        }
    }
    if (ad->validateObject("_RST") == kIOReturnSuccess) {
        IOReturn rr = ad->evaluateObject("_RST");
        char tmp[48];
        snprintf(tmp, sizeof(tmp), " rst_rv=%d", (int)rr);
        strlcat(diag, tmp, dsz);
        IODelay(100 * 1000);
    }
    if (ad->validateObject("_PS3") == kIOReturnSuccess &&
        ad->validateObject("_PS0") == kIOReturnSuccess) {
        IOReturn r3 = ad->evaluateObject("_PS3");
        IODelay(50 * 1000);
        IOReturn r0 = ad->evaluateObject("_PS0");
        char tmp[64];
        snprintf(tmp, sizeof(tmp), " devps_rv=%d/%d", (int)r3, (int)r0);
        strlcat(diag, tmp, dsz);
        IODelay(100 * 1000);
    }
    /* Parent root port ACPI node: try _PS3/_PS0 or _RST too. */
    for (i = 0; i < 12; i++) {
        e = e->getParentEntry(gIOServicePlane);
        if (e == NULL)
            break;
        IOPCIDevice *br = OSDynamicCast(IOPCIDevice, e);
        if (br != NULL && (br->configRead8(0x0e) & 0x7f) == 1) {
            brdev = mtk_acpi_dev(br);
            if (brdev != NULL) {
                char tmp[160];
                int br_rst = brdev->validateObject("_RST") == kIOReturnSuccess;
                int br_ps3 = brdev->validateObject("_PS3") == kIOReturnSuccess;
                int br_ps0 = brdev->validateObject("_PS0") == kIOReturnSuccess;
                int br_pr3 = brdev->validateObject("_PR3") == kIOReturnSuccess;
                int br_pr0 = brdev->validateObject("_PR0") == kIOReturnSuccess;
                snprintf(tmp, sizeof(tmp), " brrst=%d brps=%d/%d brpr=%d/%d",
                         br_rst, br_ps3, br_ps0, br_pr3, br_pr0);
                strlcat(diag, tmp, dsz);
                if (br_pr3) {
                    OSObject *res = NULL;
                    if (brdev->evaluateObject("_PR3", &res) == kIOReturnSuccess &&
                        res != NULL) {
                        OSArray *arr = mtk_osarray_cast(res);
                        if (arr != NULL) {
                            unsigned int cnt = arr->getCount(), k;
                            unsigned int offok = 0, onok = 0;
                            for (k = 0; k < cnt && k < 8; k++) {
                                IOACPIPlatformDevice *pr =
                                    mtk_acpi_obj_cast(arr->getObject(k));
                                if (pr != NULL &&
                                    pr->evaluateObject("_OFF") == kIOReturnSuccess)
                                    offok++;
                            }
                            if (offok > 0) {
                                IODelay(200 * 1000);
                                for (k = 0; k < cnt && k < 8; k++) {
                                    IOACPIPlatformDevice *pr =
                                        mtk_acpi_obj_cast(arr->getObject(k));
                                    if (pr != NULL &&
                                        pr->evaluateObject("_ON") == kIOReturnSuccess)
                                        onok++;
                                }
                                IODelay(200 * 1000);
                            }
                            snprintf(tmp, sizeof(tmp), " brpr3n=%u/%u/%u",
                                     cnt, offok, onok);
                            strlcat(diag, tmp, dsz);
                        } else {
                            snprintf(tmp, sizeof(tmp), " brpr3cls=%s",
                                     res->getMetaClass()->getClassName());
                            strlcat(diag, tmp, dsz);
                        }
                        res->release();
                    }
                }
                if (br_rst) {
                    IOReturn rr = brdev->evaluateObject("_RST");
                    snprintf(tmp, sizeof(tmp), " brrst_rv=%d", (int)rr);
                    strlcat(diag, tmp, dsz);
                    IODelay(100 * 1000);
                } else if (br_ps3 && br_ps0) {
                    IOReturn r3 = brdev->evaluateObject("_PS3");
                    IODelay(50 * 1000);
                    IOReturn r0 = brdev->evaluateObject("_PS0");
                    snprintf(tmp, sizeof(tmp), " brps_rv=%d/%d",
                             (int)r3, (int)r0);
                    strlcat(diag, tmp, dsz);
                    IODelay(100 * 1000);
                }
                brdev->release();
            }
            break;
        }
    }
    ad->release();
}

/*
 * B1 + B3: map BAR0, run the pmctrl handshake and read the chip identity.
 * Returns false on any failure; the caller then keeps the P1 stub behaviour.
 */
bool MtkMwx::
hwProbe(IOPCIDevice *device)
{
    struct pci_attach_args pa;
    uint32_t chipid_raw, rev_raw, bound;
    char diag[64];
    int err;

    if (fHwMapped)
        return true;

    hwProp("MtkHwProbe", "probing");

    memset(&pa, 0, sizeof(pa));
    pa.pa_tag = device;
    pa.workloop = getMainWorkLoop();

    err = pci_mapreg_map(&pa, PCI_MAPREG_START, 0, 0,
                         &fBarMap, &fBarHandle, NULL, &fBarSize, 0);
    if (err != 0 || fBarMap == NULL || fBarHandle == NULL) {
        MTK_ERR("%s: BAR0 map failed (err %d)\n", __FUNCTION__, err);
        snprintf(diag, sizeof(diag), "unavailable:bar-map(err=%d)", err);
        hwProp("MtkHwProbe", diag);
        if (fBarMap != NULL) {
            fBarMap->release();
            fBarMap = NULL;
        }
        fBarHandle = NULL;
        return false;
    }
    fPciDev = device;
    fHwMapped = true;
    XYLog("%s: BAR0 mapped (%u bytes)\n", __FUNCTION__, (unsigned)fBarSize);

    {
        uint32_t asp_d = 0, asp_eb = 0, asp_ea = 0, asp_pb = 0, asp_pa = 0;
        if (mtk_pci_disable_aspm(device, &asp_d, &asp_eb, &asp_ea, &asp_pb, &asp_pa)) {
            char ad[96];
            snprintf(ad, sizeof(ad), "d=%u ep=%04x>%04x par=%04x>%04x",
                     (unsigned)asp_d, (unsigned)asp_eb, (unsigned)asp_ea,
                     (unsigned)asp_pb, (unsigned)asp_pa);
            hwProp("MtkAspm", ad);
            XYLog("%s: ASPM %s\n", __FUNCTION__, ad);
        }
    }

    {
        UInt16 devidEarly = device != NULL ?
            device->configRead16(kIOPCIConfigDeviceID) : 0;
        if (devidEarly == 0x7925 || devidEarly == 0x0717)
            fHwType = MWX_HW_MT7925;   /* provisional for MT7925 regAddr */
    }
    {
        /* Snapshot key chip state BEFORE any write so we can tell whether a
         * boot followed a real chip power cycle (LPCTL/MISC/WFSYS). */
        uint32_t pre_lp = regRead(MT_CONN_ON_LPCTL);
        uint32_t pre_misc = regRead(MT_CONN_ON_MISC);
        uint32_t pre_ws = regRead(fHwType == MWX_HW_MT7925 ?
                                  MWX7925_WFSYS_SW_RST_B : MT_WFSYS_SW_RST_B);
        uint32_t pre_lpcr = regRead(MT_TOP_LPCR_HOST_BAND0);
        int fwrv, drvrv;
        if ((pre_lp & PCIE_LPCR_HOST_OWN_SYNC) == 0 &&
            pre_ws != 0xffffffffU) {
            /* Community driver_own rule: if already driver-owned, do NOT
             * write SET_OWN/CLR_OWN.  SET_OWN moves OWN_SYNC to 4 and a
             * dead/hung MCU can never clear it back, which bricks the warm
             * re-probe after a firmware coredump. */
            fwrv = 0;
            drvrv = 0;
            hwProp("MtkPmOwn", "already-driver-own");
            XYLog("%s: already driver-owned (lp=%08x ws=%08x), skip handshake\n",
                  __FUNCTION__, pre_lp, pre_ws);
        } else {
            fwrv = mcuFwPmctrl();
            drvrv = (fwrv == 0) ? mcuDrvPmctrl() : -1;
        }
        if ((fwrv != 0 || drvrv != 0) && fHwType == MWX_HW_MT7925) {
            /* P10-2t: MT7925 uses the Connac3 fixed map/L1 remap; the
             * Connac2 TOP_RGU/PM/FLR recovery ladder below touches wrong
             * registers.  Do one simple WFSYS reset + ownership retry,
             * matching hwWfsysReset()'s MT7925 register. */
            uint32_t w0 = regRead(MWX7925_WFSYS_SW_RST_B);
            int wpoll, fwz, drvz;

            regWrite(MWX7925_WFSYS_SW_RST_B, w0 & ~WFSYS_SW_RST_B);
            IODelay(50 * 1000);
            regWrite(MWX7925_WFSYS_SW_RST_B,
                     (w0 & ~WFSYS_SW_RST_B) | WFSYS_SW_RST_B);
            wpoll = regPoll(MWX7925_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE,
                            WFSYS_SW_INIT_DONE, 2000);
            IODelay(50 * 1000);
            fwz = mcuFwPmctrl();
            drvz = (fwz == 0) ? mcuDrvPmctrl() : -1;
            snprintf(diag, sizeof(diag),
                     "mt7925 own retry wpoll=%d fw=%d drv=%d", wpoll, fwz, drvz);
            hwProp("MtkHwProbeDiag", diag);
            XYLog("%s: %s\n", __FUNCTION__, diag);
            if (fwz == 0 && drvz == 0) {
                fwrv = 0;
                drvrv = 0;
            } else {
                hwProp("MtkHwProbe",
                       fwz != 0 ? "unavailable:mt7925-fw-own-timeout"
                                : "unavailable:mt7925-drv-own-timeout");
                hwTeardown();
                return false;
            }
        }
        if (fwrv != 0 || drvrv != 0) {
            /* Recovery ladder for a hung on-chip MCU (e.g. firmware coredump
             * left running across a warm reboot):
             *   1) direct WFSYS register reset
             *   2) PCI PM D3hot -> D0 function reset
             *   3) PCIe Function Level Reset (if FLR capable)
             * Retry the LPCTL ownership handshake after each step. */
            uint32_t lp0 = regRead(MT_CONN_ON_LPCTL);
            uint32_t cfg[16];
            uint16_t pm_before = 0, pm_after = 0, dc2c = 0, bctl = 0;
            uint16_t bc_assert = 0, bc_release = 0;
            uint32_t dc2 = 0, brdepth = 0;
            uint32_t cmd0 = device->configRead32(0x04);
            uint32_t bar0_0 = device->configRead32(0x10);
            uint32_t bar1_0 = device->configRead32(0x14);
            uint32_t chip0 = regRead(MT_HW_CHIPID);
            uint32_t misc0 = regRead(MT_CONN_ON_MISC);
            uint32_t wsys0 = regRead(MT_WFSYS_SW_RST_B);
            uint32_t lpcr0 = regRead(MT_TOP_LPCR_HOST_BAND0);
            uint32_t cb0 = regRead(0x70002600);   /* MT_CBTOP_RGU_WF_SUBSYS_RST */
            uint32_t post_id = 0, post_cmd = 0, post_bar = 0, rbar = 0, chip5 = 0;
            uint32_t scap = 0, slot_depth = 0, slot_cap = 0, chip6 = 0;
            uint32_t chip7 = 0, lp7 = 0;
            int fw7 = -1, drv7 = -1;
            char acpistr[256];
            uint16_t sctl0 = 0, sctl_a = 0, sctl1 = 0;
            uint32_t udma_sel = 0, ust0 = 0, ust1 = 0, cbr0 = 0, cbrA = 0, cbrR = 0;
            bool pm_ok = false, flr_ok = false, br_ok = false, slot_ok = false;
            int lprv = -1, wpoll = -1, cbr_wt = -1;
            int fwz = -1, drvz = -1, fw2 = -1, drv2 = -1;
            int fw3 = -1, drv3 = -1, fw4 = -1, drv4 = -1, fw5 = -1, drv5 = -1;
            int fw6 = -1, drv6 = -1;
            int fwC = -1, drvC = -1;
            uint32_t lpz = 0, lpz2 = 0, lp1 = 0, lp3 = 0, lp4 = 0, lp5 = 0, lp6 = 0;
            uint32_t lpcr1 = 0, w0 = 0, w1 = 0, w2 = 0, cb1 = 0, cbm = 0, miscC = 0;
            uint32_t lpcrA = 0, lpcrB = 0, topmisc = 0, topmisc2 = 0, connstat = 0;
            uint32_t pwr0 = 0, pwr1 = 0;
            bool ok = false;
            char pd[2304];

            /* Stage 0a: clean community-style recovery.  Do NOT write
             * LPCTL=0 or redundant CLR_OWN before this: it can desync the
             * ROM LPCTL state machine.  Pulse WFSYS reset, poll INIT_DONE
             * up to 2 s plus 50 ms ROM settle, then hand ownership
             * SET_OWN -> CLR_OWN (skip if already driver-owned). */
            w0 = regRead(MT_WFSYS_SW_RST_B);
            regWrite(MT_WFSYS_SW_RST_B, w0 & ~WFSYS_SW_RST_B);
            IODelay(50 * 1000);
            w1 = regRead(MT_WFSYS_SW_RST_B);
            regWrite(MT_WFSYS_SW_RST_B, w1 | WFSYS_SW_RST_B);
            wpoll = regPoll(MT_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE,
                            WFSYS_SW_INIT_DONE, 2000);
            IODelay(50 * 1000);
            w2 = regRead(MT_WFSYS_SW_RST_B);
            lpz = regRead(MT_CONN_ON_LPCTL);
            if ((lpz & PCIE_LPCR_HOST_OWN_SYNC) == 0) {
                fwz = 0;
                drvz = 0;
            } else {
                fwz = mcuFwPmctrl();
                if (fwz == 0)
                    drvz = mcuDrvPmctrl();
            }
            lpz2 = regRead(MT_CONN_ON_LPCTL);
            if (fwz == 0 && drvz == 0)
                ok = true;

            /* Stage 0a2: if a stuck OWN_SYNC (4) could not be cleared by the
             * normal handshake, try issuing CLR_OWN while WFSYS is held in
             * reset. */
            if (!ok) {
                uint32_t cw0 = regRead(MT_WFSYS_SW_RST_B);
                regWrite(MT_WFSYS_SW_RST_B, cw0 & ~WFSYS_SW_RST_B);
                IODelay(20 * 1000);
                regWrite(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
                IODelay(20 * 1000);
                regWrite(MT_WFSYS_SW_RST_B, cw0 | WFSYS_SW_RST_B);
                wpoll = regPoll(MT_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE,
                                WFSYS_SW_INIT_DONE, 2000);
                IODelay(50 * 1000);
                w2 = regRead(MT_WFSYS_SW_RST_B);
                lpz2 = regRead(MT_CONN_ON_LPCTL);
                if ((lpz2 & PCIE_LPCR_HOST_OWN_SYNC) == 0) {
                    fwz = 0;
                    drvz = 0;
                } else {
                    fwz = mcuFwPmctrl();
                    if (fwz == 0)
                        drvz = mcuDrvPmctrl();
                }
                lpz2 = regRead(MT_CONN_ON_LPCTL);
                if (fwz == 0 && drvz == 0)
                    ok = true;
            }

            /* Stage 0a3: mt7915-style keyed TOP RGU WFSYS power cycle
             * (MT_TOP_PWR_CTRL @ 0x18000000).  Re-executes the WFSYS ROM and
             * may clear a stuck CONN_INFRA ownership sync without a full
             * chip power cycle. */
            if (!ok) {
                uint32_t val;
                pwr0 = regRead(MT_TOP_RGU_PWR_CTRL);
                val = MT_TOP_RGU_PWR_KEY | MT_TOP_RGU_PWR_SW_PWR_ON |
                      MT_TOP_RGU_PWR_PWR_ON | MT_TOP_RGU_PWR_SW_RST;
                regWrite(MT_TOP_RGU_PWR_CTRL, val);
                val &= ~MT_TOP_RGU_PWR_SW_RST;
                regWrite(MT_TOP_RGU_PWR_CTRL, val);
                IODelay(20 * 1000);
                val |= MT_TOP_RGU_PWR_SW_RST;
                regWrite(MT_TOP_RGU_PWR_CTRL, val);
                IODelay(20 * 1000);
                val &= ~MT_TOP_RGU_PWR_SW_RST;
                val |= MT_TOP_RGU_PWR_HW_CTRL;
                regWrite(MT_TOP_RGU_PWR_CTRL, val);
                IODelay(100 * 1000);
                pwr1 = regRead(MT_TOP_RGU_PWR_CTRL);
                lpz = regRead(MT_CONN_ON_LPCTL);
                w2 = regRead(MT_WFSYS_SW_RST_B);
                if ((lpz & PCIE_LPCR_HOST_OWN_SYNC) == 0) {
                    fwz = 0;
                    drvz = 0;
                } else {
                    fwz = mcuFwPmctrl();
                    if (fwz == 0)
                        drvz = mcuDrvPmctrl();
                }
                lpz2 = regRead(MT_CONN_ON_LPCTL);
                if (fwz == 0 && drvz == 0)
                    ok = true;
            }

            /* Stage 0b: stop/reset WFDMA0 first (previous boot may have left
             * it running with stale rings), then TOP_LPCR host ownership +
             * raw WFSYS register pulse. */
            if (!ok) {
                regRmw(MT_WFDMA0_GLO_CFG, 0,
                       MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
                       MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
                       MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
                       MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);
                regPoll(MT_WFDMA0_GLO_CFG, 0,
                        MT_WFDMA0_GLO_CFG_TX_DMA_BUSY |
                        MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
                regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0,
                       MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
                regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS,
                       MT_DMASHDL_DMASHDL_BYPASS);
                regRmw(MT_WFDMA0_RST, 0,
                       MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
                regRmw(MT_WFDMA0_RST,
                       MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST,
                       MT_WFDMA0_RST_DMASHDL_ALL_RST | MT_WFDMA0_RST_LOGIC_RST);
                IODelay(20 * 1000);
                /* Try a WFSYS ownership hand-off cycle: FW_OWN -> 0 -> DRV_OWN
                 * (mt7921_mcu_exit hands back to firmware via FW_OWN). */
                regWrite(MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_FW_OWN);
                IODelay(100 * 1000);
                lpcrA = regRead(MT_TOP_LPCR_HOST_BAND0);
                regWrite(MT_TOP_LPCR_HOST_BAND0, 0);
                IODelay(50 * 1000);
                lpcrB = regRead(MT_TOP_LPCR_HOST_BAND0);
                regWrite(MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_DRV_OWN);
                IODelay(50 * 1000);
                lprv = regPoll(MT_TOP_LPCR_HOST_BAND0, 0, MT_TOP_LPCR_HOST_FW_OWN, 500);
                lpcr1 = regRead(MT_TOP_LPCR_HOST_BAND0);
                topmisc = regRead(0x180600f0);
                connstat = regRead(0x7c053c10);
                w0 = regRead(MT_WFSYS_SW_RST_B);
                regWrite(MT_WFSYS_SW_RST_B, w0 & ~WFSYS_SW_RST_B);
                IODelay(50 * 1000);
                w1 = regRead(MT_WFSYS_SW_RST_B);
                regWrite(MT_WFSYS_SW_RST_B, w1 | WFSYS_SW_RST_B);
                IODelay(50 * 1000);
                w2 = regRead(MT_WFSYS_SW_RST_B);
                wpoll = regPoll(MT_WFSYS_SW_RST_B, WFSYS_SW_INIT_DONE,
                                WFSYS_SW_INIT_DONE, 500);
                topmisc2 = regRead(0x180600f0);
                IODelay(20 * 1000);
                fw2 = mcuFwPmctrl();
                if (fw2 == 0)
                    drv2 = mcuDrvPmctrl();
                lp1 = regRead(MT_CONN_ON_LPCTL);
                if (fw2 == 0 && drv2 == 0)
                    ok = true;
            }

            /* Stage 0c: CBTOP RGU whole Wi-Fi subsystem reset (Linux
             * mt792xu_wfsys_reset sequence: assert bit0, delay, release,
             * select UDMA conn-infra status, poll WFSYS_INIT_DONE bit22). */
            if (!ok) {
                udma_sel = regRead(0x74000a24);
                regWrite(0x74000a24, 0);
                ust0 = regRead(0x74000a20);
                cbr0 = regRead(0x70002600);
                regWrite(0x70002600, cbr0 | 1u);       /* assert WF_WHOLE_PATH */
                IODelay(20 * 1000);
                cbrA = regRead(0x70002600);
                regWrite(0x70002600, cbr0 & ~1u);      /* release */
                IODelay(20 * 1000);
                cbrR = regRead(0x70002600);
                ust1 = regRead(0x74000a20);
                for (cbr_wt = 0; cbr_wt < 100; cbr_wt++) {
                    IODelay(20 * 1000);
                    ust1 = regRead(0x74000a20);
                    if (ust1 & (1u << 22))       /* MT_UDMA_CONN_WFSYS_INIT_DONE */
                        break;
                }
                cbm = regRead(0x70002600);
                cb1 = regRead(0x74000a20);
                miscC = regRead(MT_CONN_ON_MISC);
                fwC = mcuFwPmctrl();
                if (fwC == 0)
                    drvC = mcuDrvPmctrl();
                lp3 = regRead(MT_CONN_ON_LPCTL);
                if (fwC == 0 && drvC == 0)
                    ok = true;
            }

            if (!ok) {
                mtk_pci_save_cfg(device, cfg);
                pm_ok = mtk_pci_pm_reset(device, &pm_before, &pm_after);
                if (pm_ok) {
                    mtk_pci_restore_cfg(device, cfg);
                    IODelay(50 * 1000);
                    fw3 = mcuFwPmctrl();
                    if (fw3 == 0)
                        drv3 = mcuDrvPmctrl();
                    lp4 = regRead(MT_CONN_ON_LPCTL);
                    if (fw3 == 0 && drv3 == 0)
                        ok = true;
                }
            }
            if (!ok) {
                mtk_pci_save_cfg(device, cfg);
                flr_ok = mtk_pci_flr_reset(device, &dc2, &dc2c);
                if (flr_ok) {
                    mtk_pci_restore_cfg(device, cfg);
                    IODelay(100 * 1000);
                    fw4 = mcuFwPmctrl();
                    if (fw4 == 0)
                        drv4 = mcuDrvPmctrl();
                    lp4 = regRead(MT_CONN_ON_LPCTL);
                    if (fw4 == 0 && drv4 == 0)
                        ok = true;
                }
            }
            if (!ok) {
                mtk_pci_save_cfg(device, cfg);
                br_ok = mtk_pci_bridge_reset(device, &bctl, &brdepth,
                                             &bc_assert, &bc_release);
                if (br_ok) {
                    /* Wait for downstream config access to come back after
                     * the secondary bus reset (link retrain). */
                    int wt;
                    for (wt = 0; wt < 100; wt++) {
                        post_id = device->configRead32(0);
                        if (post_id == cfg[0])
                            break;
                        IODelay(10 * 1000);
                    }
                    post_cmd = device->configRead32(0x04);
                    post_bar = device->configRead32(0x10);
                    mtk_pci_restore_cfg(device, cfg);
                    IODelay(20 * 1000);
                    rbar = device->configRead32(0x10);
                    IODelay(30 * 1000);
                    chip5 = regRead(MT_HW_CHIPID);
                    fw5 = mcuFwPmctrl();
                    if (fw5 == 0)
                        drv5 = mcuDrvPmctrl();
                    lp5 = regRead(MT_CONN_ON_LPCTL);
                    if (fw5 == 0 && drv5 == 0)
                        ok = true;
                }
            }
            if (!ok) {
                mtk_pci_save_cfg(device, cfg);
                slot_ok = mtk_pci_slot_power_cycle(device, &scap, &sctl0,
                                                   &sctl_a, &sctl1, &slot_depth,
                                                   &slot_cap);
                if (slot_ok) {
                    int wt;
                    for (wt = 0; wt < 100; wt++) {
                        post_id = device->configRead32(0);
                        if (post_id == cfg[0])
                            break;
                        IODelay(10 * 1000);
                    }
                    mtk_pci_restore_cfg(device, cfg);
                    IODelay(50 * 1000);
                    chip6 = regRead(MT_HW_CHIPID);
                    fw6 = mcuFwPmctrl();
                    if (fw6 == 0)
                        drv6 = mcuDrvPmctrl();
                    lp6 = regRead(MT_CONN_ON_LPCTL);
                    if (fw6 == 0 && drv6 == 0)
                        ok = true;
                }
            }
            if (!ok) {
                int wt;
                mtk_pci_save_cfg(device, cfg);
                mtk_acpi_try_reset(device, acpistr, sizeof(acpistr));
                IODelay(100 * 1000);
                for (wt = 0; wt < 100; wt++) {
                    post_id = device->configRead32(0);
                    if (post_id == cfg[0])
                        break;
                    IODelay(10 * 1000);
                }
                mtk_pci_restore_cfg(device, cfg);
                IODelay(50 * 1000);
                chip7 = regRead(MT_HW_CHIPID);
                fw7 = mcuFwPmctrl();
                if (fw7 == 0)
                    drv7 = mcuDrvPmctrl();
                lp7 = regRead(MT_CONN_ON_LPCTL);
                if (fw7 == 0 && drv7 == 0)
                    ok = true;
            }
            snprintf(pd, sizeof(pd),
                     "pre lp=%08x misc=%08x ws=%08x lpcr=%08x; pwr=%08x>%08x; "
                     "init cmd=%08x bar0=%08x bar1=%08x chip=%08x lp=%08x misc=%08x ws=%08x lpcr=%08x cb=%08x; "
                     "first fw=%d drv=%d; "
                     "lpz=%08x fw=%d drv=%d lpz2=%08x; "
                     "lpcr retry=%d lpa=%08x lpb=%08x lpcr=%08x tm=%08x/%08x cs=%08x w=%08x/%08x/%08x wp=%d fw=%d drv=%d lp=%08x; "
                     "cb udma=%08x>%08x sel=%08x cbr=%08x/%08x/%08x wt=%d misc=%08x fw=%d drv=%d lp=%08x; "
                     "pm=%d b=%04x a=%04x fw=%d drv=%d lp=%08x; "
                     "flr=%d cap2=%08x ctl2=%04x fw=%d drv=%d lp=%08x; "
                     "bus=%d d=%u bc=%04x bcA=%04x bcR=%04x pid=%08x pcmd=%08x pbar=%08x rbar=%08x chip=%08x fw=%d drv=%d lp=%08x; "
                     "slot=%d d=%u cap=%08x scap=%08x ctl=%04x/%04x/%04x chip=%08x fw=%d drv=%d lp=%08x; "
                     "acpi[%s] chip=%08x fw=%d drv=%d lp=%08x",
                     pre_lp, pre_misc, pre_ws, pre_lpcr, pwr0, pwr1,
                     cmd0, bar0_0, bar1_0, chip0, lp0, misc0, wsys0, lpcr0, cb0,
                     fwrv, drvrv,
                     lpz, fwz, drvz, lpz2,
                     lprv, lpcrA, lpcrB, lpcr1, topmisc, topmisc2, connstat,
                     w0, w1, w2, wpoll, fw2, drv2, lp1,
                     ust0, ust1, udma_sel, cbr0, cbrA, cbrR, cbr_wt,
                     miscC, fwC, drvC, lp3,
                     pm_ok ? 1 : 0, pm_before, pm_after, fw3, drv3, lp4,
                     flr_ok ? 1 : 0, dc2, dc2c, fw4, drv4, lp4,
                     br_ok ? 1 : 0, (unsigned)brdepth, bctl,
                     bc_assert, bc_release, post_id, post_cmd, post_bar,
                     rbar, chip5, fw5, drv5, lp5,
                     slot_ok ? 1 : 0, (unsigned)slot_depth, slot_cap, scap,
                     sctl0, sctl_a, sctl1, chip6, fw6, drv6, lp6,
                     acpistr, chip7, fw7, drv7, lp7);
            hwProp("MtkHwProbeDiag", pd);
            MTK_ERR("%s: pmctrl failed, %s\n", __FUNCTION__, pd);
            if (!ok) {
                uint32_t miscEnd = regRead(MT_CONN_ON_MISC);
                uint32_t lpEnd = regRead(MT_CONN_ON_LPCTL);
                char rd2[160];
                snprintf(rd2, sizeof(rd2),
                         "pmctrl failure end: misc=%08x lp=%08x n9=%u",
                         miscEnd, lpEnd, (unsigned)(miscEnd & 3));
                hwProp("MtkRecoveryDiag", rd2);
                if ((miscEnd & MT_TOP_MISC2_FW_N9_RDY) == MT_TOP_MISC2_FW_N9_RDY) {
                    /* Firmware N9 still resident (warm boot keeps chip state)
                     * but its LPCTL handshake thread is hung.  Continue
                     * attach so DMA rings get initialized and mwxLoadFirmware
                     * can send MCU_CMD_NIC_POWER_CTRL (restart) to the MCU. */
                    fPmHandshakeFailed = true;
                    hwProp("MtkHwProbe", "ok");
                    ok = true;
                } else {
                    hwProp("MtkHwProbe",
                           fwrv != 0 ? "unavailable:fw-own-timeout"
                                     : "unavailable:drv-own-timeout");
                    hwTeardown();
                    return false;
                }
            }
        }
    }

    chipid_raw = regRead(MT_HW_CHIPID);
    rev_raw = regRead(MT_HW_REV);
    bound = regRead(MT_HW_BOUND);
    fChipId = chipid_raw & 0xffff;
    fHwRev = rev_raw & 0xff;
    /* P9a-1: chip family detection (Linux mt7921_pci / OpenBSD mwx):
     * 0x7961 with MT_HW_BOUND bit7 is MT7920 (chipid normalized to 0x7920). */
    {
        UInt16 devid = device ? device->configRead16(kIOPCIConfigDeviceID) : 0;
        uint32_t rawChipId = fChipId;
        fHwType = mwxDetectHwType(fChipId, bound, devid);
        if (rawChipId == 0x7961 && (bound & 0x80U) != 0)
            fChipId = 0x7920;
    }
    {
        const char *ht = fHwType == MWX_HW_MT7920 ? "MT7920" :
                         fHwType == MWX_HW_MT7921 ? "MT7921" :
                         fHwType == MWX_HW_MT7902 ? "MT7902" :
                         fHwType == MWX_HW_MT7925 ? "MT7925" : "MT7922";
        XYLog("%s: %s hardware: chipid=0x%04x rev=0x%02x bound=0x%08x (raw chipid=0x%08x rev=0x%08x)\n",
              __FUNCTION__, ht, fChipId, fHwRev, bound, chipid_raw, rev_raw);
        hwProp("MtkHwType", ht);
        hwProp("MtkBuild", MTK_BUILD_VARIANT);
    }

    snprintf(diag, sizeof(diag), "0x%04x", fChipId);   hwProp("MtkChipId", diag);
    snprintf(diag, sizeof(diag), "0x%02x", fHwRev);     hwProp("MtkHwRev", diag);
    snprintf(diag, sizeof(diag), "0x%08x", bound);      hwProp("MtkBound", diag);
    snprintf(diag, sizeof(diag), "0x%x", (unsigned)fBarSize); hwProp("MtkBarSize", diag);
    if (fHwType == MWX_HW_MT7925) {
        /* P10-1d: OpenBSD mwx_attach enables EMI sleep-protect before the
         * WFSYS reset on MT7925.  Skipped for all Connac2 chips. */
        regRmw(MT_HW_EMI_CTL, MT_HW_EMI_CTL_SLPPROT_EN,
               MT_HW_EMI_CTL_SLPPROT_EN);
    }
    hwProp("MtkHwProbe", "ok");
    return true;
}

static bool
mtk_fw_name_present(const char *name)
{
    if (name == NULL)
        return false;
    for (int i = 0; i < fwNumber; i++) {
        if (fwList[i].name != NULL && strcmp(fwList[i].name, name) == 0)
            return true;
    }
    return false;
}

static bool
mtk_fw_blobs_present(MwxHwType t)
{
    return mtk_fw_name_present(mwxFwPatchName(t)) &&
           mtk_fw_name_present(mwxFwRamName(t));
}

bool MtkMwx::
mtk_match(IOPCIDevice *device)
{
    if (device == NULL)
        return false;
    UInt16 vendor = device->configRead16(kIOPCIConfigVendorID);
    UInt16 devid = device->configRead16(kIOPCIConfigDeviceID);
    if (vendor != 0x14c3)
        return false;
    /* P10-4y: emergency rollback gate for Connac3 hardware: boot with
     * -mtkno7925 to leave MT7925/RZ717 unbound without rebuilding the kext
     * (MT7922/MT7921 paths are unaffected). */
    if (devid == 0x7925 || devid == 0x0717) {
        int no7925 = 0;
        if (PE_parse_boot_argn("-mtkno7925", &no7925, sizeof(no7925)) &&
            no7925)
            return false;
    }
    /* P9a: only bind Connac2 sibling PCI IDs when their firmware blobs are
     * actually embedded in FwBinary.cpp (P9a-2).  MT7921 (0x7961/0x0608) can
     * be MT7920 depending on MT_HW_BOUND bit7, so require both firmware sets.
     * This keeps unsupported sibling cards on the unbound/stub path instead
     * of attaching a non-functional interface. */
    return mwxPciDevidSupportedEx(devid,
                                  mtk_fw_blobs_present(MWX_HW_MT7920),
                                  mtk_fw_blobs_present(MWX_HW_MT7921),
                                  mtk_fw_blobs_present(MWX_HW_MT7922),
                                  mtk_fw_blobs_present(MWX_HW_MT7902),
                                  mtk_fw_blobs_present(MWX_HW_MT7925));
}

bool MtkMwx::
attach(IOPCIDevice *device)
{
    struct ieee80211com *ic = get80211Controller();
    struct _ifnet *ifp;

    if (ic == NULL)
        return false;
    ifp = &ic->ic_if;
    int rvDs1 = -1;
    /* Must be cleared BEFORE mwxLoadFirmware() populates fFwVer/fFwBuild;
     * clearing them in the later post-load init block wiped the version that
     * getFirmwareVersion() reports to IO80211 (system_profiler showed
     * "fw: p1-stub" even though ioreg MtkFwVer was already set). */
    fFwVer[0] = '\0';
    fFwBuild[0] = '\0';
    fHwType = MWX_HW_MT7922;
    fTxSlots = NULL;
    fTxOrphanN = 0;
    fRxAsmBuf = NULL;
    fRxAsmLen = fRxAsmFrags = fRxAsmFrames = fRxAsmDrops = 0;
    fRxSlots = NULL;
    fRxBigFrames = fRxMaxLen = 0;
    fAmsduDbgN = fAmsduDbgRxd4 = fAmsduDbgRxd2 = fAmsduDbgFc = 0;
    fAmsduDbgLen = fAmsduDbgHdr = 0;
    memset(fAmsduDbgRaw, 0, sizeof(fAmsduDbgRaw));
    memset(fAmsduFmt, 0, sizeof(fAmsduFmt));
    fAmsduNoQbit = fAmsduErrBit = fAmsduRxd3Bit = 0;
    memset(fAmsduLastSeq, 0, sizeof(fAmsduLastSeq));
    memset(fAmsduLastLen, 0, sizeof(fAmsduLastLen));
    memset(fAmsduLastRxd2, 0, sizeof(fAmsduLastRxd2));
    memset(fAmsduLastRxd1, 0, sizeof(fAmsduLastRxd1));
    memset(fAmsduHistSeq, 0, sizeof(fAmsduHistSeq));
    memset(fAmsduHistFmt, 0, sizeof(fAmsduHistFmt));
    memset(fAmsduHistLen, 0, sizeof(fAmsduHistLen));
    fAmsduHistIdx = 0;
    if (fTxLock == NULL) {
        fTxLock = IOLockAlloc();
        if (fTxLock == NULL)
            return false;
    }
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (fAwdlRxLock == NULL) {
        fAwdlRxLock = IOLockAlloc();
        if (fAwdlRxLock == NULL)
            return false;
    }
    fAwdlRxqHead = fAwdlRxqTail = 0;
    for (uint32_t qi = 0; qi < kAwdlRxQueueSize; qi++)
        fAwdlRxQueue[qi].packet = NULL;
#endif
    fTxInProgress = 0;
    fTxRaceCount = 0;
    fPmHandshakeFailed = false;
    fSuspended = 0;
    fScanReady = false;
    fMt7925BringupOnly = false;
    fMt7925PreInitOk = false;
    fMt7925ScanActive = false;
    fMt7925HifIdle = 0;
    fMt7925HifResumed = 0;
    fMt7925HifEvents = 0;
    fMt7925ScanDone = false;
    fMt7925ScanRuns = fMt7925ScanDones = fMt7925ScanTimeouts = 0;
    fMt7925ScanRxFrames = fMt7925ScanBcn = fMt7925ScanProbe = 0;
    fMt7925ScanInjected = fMt7925ScanInjectFail = 0;
    fMt7925ScanBeacons = fMt7925ScanSeqDone = 0;
    fMt7925Clc = NULL;
    fMt7925ClcLen = 0;
    fRxHdrTrans = fRxHdrTransDrop = 0;
    fRxCtlBar = 0;
    fMt7925AmsduActive = false;
    fMt7925AmsduLen = 0;
    fMt7925AmsduTick = 0;
    memset(fMcuWaitCmd, 0, sizeof(fMcuWaitCmd));
    memset(fMcuWaitDone, 0, sizeof(fMcuWaitDone));
    memset(fMcuWaitErr, 0, sizeof(fMcuWaitErr));
    memset(fMcuWaitRspLen, 0, sizeof(fMcuWaitRspLen));

    XYLog("%s: MT7922 P1 stub attach: pci %04x:%04x rev %02x\n", __FUNCTION__,
          device->configRead16(kIOPCIConfigVendorID),
          device->configRead16(kIOPCIConfigDeviceID),
          device->configRead8(kIOPCIConfigRevisionID));

    /* Nothing to bring up twice. */
    if (fAttached)
        return true;

    /* P2 B1+B3: map BAR0, pmctrl handshake, read MT_HW_CHIPID / MT_HW_REV.
     * On failure fall back to the P1 stub behaviour (interface still published). */
    if (hwProbe(device)) {
        XYLog("%s: P2 B1/B3 ok: chipid=0x%04x rev=0x%02x\n", __FUNCTION__, fChipId, fHwRev);
        /* P2 B4/B5: MCU wake + WFSYS reset + mask host interrupts. */
        if (hwWfsysReset() == 0) {
            hwIntMask();
            hwProp("MtkWfsysRst", "ok");
            hwProp("MtkIntMask", "ok");
            XYLog("%s: P2 B4/B5 ok: wfsys reset done, host interrupts masked\n", __FUNCTION__);
            /* P2 B6: DMA descriptor rings + WFDMA0 enable. */
            if (mwxDmaInit() == 0) {
                XYLog("%s: P2 B6 ok: 6 DMA rings + WFDMA0 enabled\n", __FUNCTION__);
                /* P2 B7a: RX buffer fill for RX data/MCU/FWDL rings. */
                if (mwxRxFill()) {
                    XYLog("%s: P2 B7a ok: RX buffers filled\n", __FUNCTION__);
                    /* mwx_init_hardware: force normal operation mode before FW download */
                    regWrite(MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE);
                    /* P2 B7b: MCU command channel + firmware download. */
                    if (mwxLoadFirmware() == 0) {
                        XYLog("%s: P2 B7b ok: firmware loaded\n", __FUNCTION__);
                        /* P2 B8: MAC address + PHY caps from efuse via MCU */
                        if (mcuGetNicCapability() == 0)
                            XYLog("%s: P2 B8 ok: NIC capability read\n", __FUNCTION__);
                        else
                            MTK_ERR("%s: P2 B8 unavailable: NIC capability failed\n", __FUNCTION__);
                        /* P2 B9: MCU init — fw log to host + efuse buffer mode */
                        {
                            int rvl = mcuFwLog2Host(1);
                            int rve = mcuSetEeprom();
                            char d9[32];
                            hwProp("MtkFwLog", rvl == 0 ? "ok" : "unavailable:send");
                            if (rve == 0) {
                                hwProp("MtkEeprom", "ok");
                            } else {
                                snprintf(d9, sizeof(d9), "unavailable:%d", rve);
                                hwProp("MtkEeprom", d9);
                            }
                            XYLog("%s: P2 B9 fw_log_2_host=%d set_eeprom=%d\n", __FUNCTION__, rvl, rve);
                        }
                        if (fHwType == MWX_HW_MT7925) {
                            /* P10-4c: MT7925 scan/join path enabled; Connac2
                             * MAC init/deep-sleep/pre-init commands are skipped
                             * here (mwx7925PreInit runs after net80211 attach). */
                            fMt7925BringupOnly = false;
                            hwProp("MtkMt7925Bringup", "ok (fw+niccap; preinit pending)");
                            XYLog("%s: MT7925 bringup: Connac2 pre-init skipped\n",
                                  __FUNCTION__);
                        } else {
                            /* P3 pre-init (mwx_init_hardware tail): MAC register init */
                            (void)hwMacInit();
                            /* P3 pre-init (mwx_preinit): enable deep sleep until ifnet up */
                            rvDs1 = mcuSetDeepSleep(1);
                        }
                        /* P5: we drive all rings by polling (no ISR registered);
                         * mask WFDMA host interrupts and ack pending MCU_CMD so
                         * the device isn't left with an unserviced interrupt. */
                        {
                            uint32_t is = regRead(MT_WFDMA0_HOST_INT_STA);
                            uint32_t mc = regRead(MT_MCU_CMD);
                            fLastHostIntSta = is;
                            fLastMcuCmd = mc;
                            if (mc)
                                regWrite(MT_MCU_CMD, mc);
                            if (is)
                                regWrite(MT_WFDMA0_HOST_INT_STA, is);
                            hwIntMask();
                            hwProp("MtkIntQuiesce", "ok");
                            XYLog("%s: P5 int quiesce sta=%08x mcu_cmd=%08x\n",
                                  __FUNCTION__, is, mc);
                        }
                    } else {
                        MTK_ERR("%s: P2 B7b unavailable: firmware load failed\n", __FUNCTION__);
                    }
                } else {
                    MTK_ERR("%s: P2 B7a unavailable: RX fill failed\n", __FUNCTION__);
                }
            } else {
                MTK_ERR("%s: P2 B6 unavailable: DMA init failed, unmapping BAR0\n", __FUNCTION__);
                hwTeardown();
            }
        } else {
            hwProp("MtkWfsysRst", "unavailable:wfsys-reset-timeout");
            MTK_ERR("%s: P2 B4/B5 unavailable: wfsys reset timeout, unmapping BAR0\n", __FUNCTION__);
            hwTeardown();
        }
    } else {
        MTK_ERR("%s: P2 hwProbe unavailable, falling back to P1 stub behaviour\n", __FUNCTION__);
    }

    /* --- static 802.11 capabilities (legacy rates only in P1) --- */
    ic->ic_phytype = IEEE80211_T_OFDM;
    ic->ic_opmode = IEEE80211_M_STA;
    ic->ic_state = IEEE80211_S_INIT;
    ic->ic_caps = IEEE80211_C_WEP |         /* WEP */
                  IEEE80211_C_RSN |         /* WPA/RSN */
                  IEEE80211_C_QOS |         /* WMM/QoS (HT requires WMM) */
                  IEEE80211_C_TX_AMPDU |    /* TX A-MPDU (hardware TX BA:
                                             * Linux mt7921 sets up WTBL/STA
                                             * originator BA; lets MAC aggregate
                                             * TX frames (ACKs) into A-MPDU) */
                  IEEE80211_C_AMSDU_IN_AMPDU | /* A-MSDU in A-MPDU (matches
                                              * itlwm/Intel; ADDBA Response
                                              * AMSDU-permitted bit = 1) */
                  IEEE80211_C_SCANALL |     /* device scans all channels at once */
                  IEEE80211_C_SCANALLBAND | /* device scans all bands at once */
                  IEEE80211_C_SHSLOT |      /* short slot time supported */
                  IEEE80211_C_SHPREAMBLE;   /* short preamble supported */
    /* P5: enable 802.11n HT20 (fixed MCS for protected data; AP may send HT
     * rates; no A-MPDU/QoS yet). */
    /* P5 isolation experiment B: HT + QoS capability, but omit WME info IE
     * from assoc request to separate HT caps from WME info as the AP delay
     * trigger. */
    ic->ic_htcaps = (IEEE80211_HTCAP_SMPS_DIS << IEEE80211_HTCAP_SMPS_SHIFT) |
                    IEEE80211_HTCAP_CBW20_40 |
                    IEEE80211_HTCAP_SGI20 | IEEE80211_HTCAP_SGI40 |
                    IEEE80211_HTCAP_LDPC |
                    IEEE80211_HTCAP_AMSDU7935; /* match Linux mt7921 */
    ic->ic_flags |= IEEE80211_F_QOS;
    ic->ic_htxcaps = 0;
    ic->ic_txbfcaps = 0;
    ic->ic_aselcaps = 0;
    ic->ic_vhtcaps = 0;
    ic->ic_hecaps = 0;
    ic->ic_ampdu_params = (IEEE80211_AMPDU_PARAM_SS_4 | 0x3);
    memset(ic->ic_sup_mcs, 0, sizeof(ic->ic_sup_mcs));
    /* P5: 2SS HT20 MCS0-15 was tested earlier (2026-12-23) and negotiated
     * fine (MCS15 2SS) but throughput dropped to ~0.6 MB/s on a mesh child
     * BSSID; now with RLM/IFS_TIME and BSSID diagnostics re-test 2SS on
     * whichever AP the external antenna selects. */
    ic->ic_sup_mcs[0] = 0xff;       /* MCS 0-7 (1SS) */
    ic->ic_sup_mcs[1] = 0xff;       /* MCS 8-15 (2SS) */
    ic->ic_sup_mcs[2] = 0x00;
    ic->ic_tx_mcs_set = IEEE80211_TX_MCS_SET_DEFINED;

    /* VHT80 (802.11ac): mirror itlwm iwm_setup_vht_rates() for 2SS MCS0-9
     * with short GI80.  F_VHTON itself is set after ieee80211_media_init()
     * below (as itlwm does in iwm_init) so media_init still installs
     * F_HTON and both IE sets appear in the assoc request. */
    ic->ic_vhtcaps = IEEE80211_VHTCAP_SHORT_GI_80 |
                     IEEE80211_VHTCAP_RXSTBC_1 |
                     IEEE80211_VHTCAP_RXLDPC |
                     IEEE80211_VHTCAP_MAX_MPDU_LENGTH_11454 |
                     IEEE80211_VHTCAP_SU_BEAMFORMEE_CAPABLE |
                     (3U << IEEE80211_VHTCAP_BEAMFORMEE_STS_SHIFT) |
                     (IEEE80211_VHTCAP_MAX_AMPDU_1024K <<
                      IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT) |
                     IEEE80211_VHTCAP_MU_BEAMFORMEE_CAPABLE;
    /* P9a-3: VHT160 is MT7922-only; MT7921/MT7920/MT7902 are 80MHz. */
    if (fHwType == MWX_HW_MT7922)
        ic->ic_vhtcaps |= IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ |
                          IEEE80211_VHTCAP_SHORT_GI_160;
    ic->ic_vht_rx_mcs_map = htole16(0xfffa); /* 2SS MCS0-9 */
    ic->ic_vht_tx_mcs_map = htole16(0xfffa);
    ic->ic_vht_rx_highest = 0;
    ic->ic_vht_tx_highest = 0;
    memset(ic->ic_vht_sup_mcs, 0, sizeof(ic->ic_vht_sup_mcs));
    ic->ic_vht_sup_mcs[0] = 0x03ff; /* MCS 0-9 */
    ic->ic_vht_sup_mcs[1] = 0x03ff; /* 2SS MCS 0-9 */

    ic->ic_sup_rates[IEEE80211_MODE_11A] = ieee80211_std_rateset_11a;
    ic->ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
    ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;

    if (fHaveMac)
        IEEE80211_ADDR_COPY(ic->ic_myaddr, fRealMac);
    else
        IEEE80211_ADDR_COPY(ic->ic_myaddr, kMtkStubMac);
    mtk_stub_init_channels(ic, fHwType == MWX_HW_MT7922);
    if (fFwLoaded) {
        if (fHwType == MWX_HW_MT7925) {
            fMt7925BringupOnly = false;
            fMt7925PreInitOk = (mwx7925PreInit(ic) == 0);
            fScanReady = fMt7925PreInitOk;
            hwProp("MtkMt7925Bringup",
                   fScanReady ? "ok (fw+niccap+preinit; scanReady=1)" :
                                "unavailable (preinit; scanReady=0)");
        } else {
        /* P3 pre-init (mwx_init head): deep_sleep off, MAC enable, channel domain */
        int rvd0 = mcuSetDeepSleep(0);
        int rvme = mcuSetMacEnable(0, 1);
        int rvcd = mcuSetChannelDomain(ic);
        int rvrt = mcuSetRateTxpower();
        char dp[48];

        if (rvDs1 == 0 && rvd0 == 0)
            hwProp("MtkDeepSleep", "ok");
        else
            hwProp("MtkDeepSleep", rvDs1 != 0 ? "unavailable:send(1)" : "unavailable:send(0)");
        if (rvme == 0) {
            hwProp("MtkMacEnable", "ok");
        } else {
            snprintf(dp, sizeof(dp), "unavailable:%d", rvme);
            hwProp("MtkMacEnable", dp);
        }
        hwProp("MtkChanDom", rvcd == 0 ? "ok" : "unavailable:send");
        hwProp("MtkRatePwr", rvrt == 0 ? "ok" : "unavailable:send");
        macResetCounters();
        {
            int rvad = mcuUniAddDev(true);
            int rvtx = mcuSetEdca(ic);
            char da[48];
            if (rvad == 0) {
                hwProp("MtkAddDev", "ok");
            } else if (rvad == EIO) {
                snprintf(da, sizeof(da), "unavailable:status-0x%x", (unsigned)fAddDevStatus);
                hwProp("MtkAddDev", da);
            } else {
                snprintf(da, sizeof(da), "unavailable:%d", rvad);
                hwProp("MtkAddDev", da);
            }
            hwProp("MtkSetTx", rvtx == 0 ? "ok" : "unavailable:send");
            XYLog("%s: P3 pre-init add_dev=%d status=0x%x set_edca=%d\n",
                  __FUNCTION__, rvad, (unsigned)fAddDevStatus, rvtx);
            {
                /* P3 scan diagnostics: dump MAC RX filter regs, then relax drop
                 * bits (mcast/bcast/other-bss/other-uc/other-beacon/other-tim)
                 * so scan beacons/probe responses can reach the host rings. */
                uint32_t pre0 = regRead(MT_WF_RFCR(0));
                uint32_t pre1 = regRead(MT_WF_RFCR(1));
                const uint32_t relax = mtkRfcrRelaxMask();
                regRmw(MT_WF_RFCR(0), 0, relax);
                regRmw(MT_WF_RFCR(1), 0, relax);
                uint32_t post0 = regRead(MT_WF_RFCR(0));
                uint32_t post1 = regRead(MT_WF_RFCR(1));
                char rd[160];
                snprintf(rd, sizeof(rd), "pre=%08x,%08x post=%08x,%08x",
                         (unsigned)pre0, (unsigned)pre1, (unsigned)post0, (unsigned)post1);
                hwProp("MtkRfcr", rd);
                snprintf(rd, sizeof(rd), "b0=%08x,%08x b1=%08x,%08x",
                         (unsigned)regRead(0x820cd070), (unsigned)regRead(0x820cd074),
                         (unsigned)regRead(0x820cd170), (unsigned)regRead(0x820cd174));
                hwProp("MtkMdp", rd);
            }
            fScanReady = (rvad == 0 && rvtx == 0);
        }
        XYLog("%s: P3 pre-init deep_sleep=%d/%d mac_enable=%d chan_dom=%d rate_txpower=%d\n",
              __FUNCTION__, rvDs1, rvd0, rvme, rvcd, rvrt);
        }
    }
    ic->ic_ibss_chan = &ic->ic_channels[1];
    ic->ic_max_rssi = (u_int8_t)(-33 - MTK_MIN_DBM);   /* -33 .. -100 dBm range (67) */

    /* --- ifnet glue expected by the OpenBSD net80211 port --- */
    ifp->if_softc = this;
    ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST | IFF_DEBUG;
    ifp->if_ioctl = mtk_stub_ioctl;
    ifp->if_start = mtk_stub_start;
    ifp->if_watchdog = mtk_stub_watchdog;
    strlcpy(ifp->if_xname, "mtk0", IFNAMSIZ);
    fTxWcid = 1;
    fCurChan = 0;
    fCurChanCenter = 0;
    fCurChanBw = 0;
    fCurChanValid = false;
    fStaAdded = false;
    fAuthTestDone = false;
    fAuthTestTries = 0;
    fAuthRetryTick = 0;
    fCrashReported = false;
    fCrashPending = false;
    fInReinit = false;
    fCrashReason = 0;
    fCrashRecoveries = 0;
    fMcuTimeouts = 0;
    fMcuTimeoutStreak = 0;
    fLastRecoverTick = 0;
    fRecoverCall = NULL;
    fShutdownLeaveCall = NULL;
    fRecoverScheduled = false;
    fDeferDisable = false;
    fPsReassert = false;
    fPsReassertCount = 0;
    fReconnecting = false;
    memset(fNsHist, 0, sizeof(fNsHist));
    memset(fNsTs, 0, sizeof(fNsTs));
    memset(fNsPort, 0, sizeof(fNsPort));
    fNsHistIdx = 0;
    fRxCtrlN = fRxCtrlBar = fRxCtrlBa = fRxCtrlAck = 0;
    fRxCtrlRts = fRxCtrlCts = fRxCtrlOther = 0;
    fRxCtrlLastFc = fRxCtrlLastLen = fRxCtrlLastRxd1 = 0;
    fRxCtrlBarRawLen = 0;
    memset(fRxCtrlBarRaw, 0, sizeof(fRxCtrlBarRaw));
    fRunTick = 0;
    fStuckTick = 0;
    fStuckReconnects = 0;
    fStuckDirectTried = false;
    fRunEapolBase = 0;
    fEarlyRetryCount = 0;
    fEarlyRetryDone = false;
    fPmWakeSession = false;
    fEverConnected = false;
    fEvtRingIdx = 0;
    fEvtPubIdx = 0;
    memset(fEvtRing, 0, sizeof(fEvtRing));
    fEvtPub[0] = '\0';
    fLastPortValid = false;
    fEvtLastDeauthN = 0;
    fEvtLastDisassocN = 0;
    fRelWpaSig = 0xffffffffu;
    fRxRxd3More = fRxRxd3End = fRxWidxLast = 0;
    fScanStartTick = 0;
    fScanActive = false;
    fScanPending = false;
    fLinkDownPending = false;
    memset(fLastRunBssid, 0, sizeof(fLastRunBssid));
    fLastRunChan = fLastRunBand = 0;
    fLastRunValid = false;
    fLastRunTick = 0;
    memset(fJoinScanBssid, 0, sizeof(fJoinScanBssid));
    fJoinScanChan = fJoinScanBand = 0;
    fScanFastPending = false;
    fScanRestartReq = false;
    fScanTargetOnly = false;
    fScanTargetTried = false;
    fScanFastDone = false;
    fFastScanStreak = 0;
    fScanIdleTick = 0;
    fScanWatchdogCount = 0;
    fLastDeauthTick = 0;
    fWclLeaveTick = 0;
    memset(fBssChanBssid, 0, sizeof(fBssChanBssid));
    memset(fBssChanNum, 0, sizeof(fBssChanNum));
    memset(fBssChanBand, 0, sizeof(fBssChanBand));
    memset(fBssChanTick, 0, sizeof(fBssChanTick));
    fBssChanNext = 0;
    fBgScanReq = 0;
    fBgScanActive = 0;
    fBgScanRuns = 0;
    fBgScanDone = 0;
    fBgScanTimeout = 0;
    fBgScanTick = 0;
    fBgScanEndTick = 0;
    fBgScanSkips = 0;
    memset(fBgScanCh, 0, sizeof(fBgScanCh));
    memset(fBgScanBand, 0, sizeof(fBgScanBand));
    fBgScanNchan = 0;
    fInNewState = false;
    fPendingNsValid = false;
    fInKeyUpdate = false;
    /* 2026-12-25: hardware CCMP offload is now the default (WTBL nested-TLV
     * layout fixed + default DCR0 0x34200; verified hwdec>0, wep/nokey=0,
     * 41.5 MB/s vs sw 38.4 MB/s).  MTHW0 falls back to software CCMP. */
    fHwCrypto = true;
    fHwCryptoOrig = true;
    fHwDbg = false;
    hwProp("MtkHwCrypto", "default state=on");
    fHwCryptoReq = -1;
    fHwCryptoRevertTick = 0;
    fKeyPairValid = false;
    fKeyGroupValid = false;
    fTxForceFixed = false;
    fTxNoStatus = false;
    fTxForceStatus = false;
    fTxForceQidx = -1;
    fTxPingSeq = 0;
    fBurstSubmitUs = 0;
    fBurstDmaUs = 0xffffffffU;
    fEdcaProfile = 0;
    fEdcaReqProfile = -1;
    fTmacReq = -1;
    fPmReq = -1;
    fExpNoAck = 0;
    fExpNoBaDis = 0;
    fExpPktFmt = -1;
    fDbgReq = 0;
    fBssSlotOverride = -1;
    memset(fBssidPin, 0, sizeof(fBssidPin));
    memset(fBssidPinReq, 0, sizeof(fBssidPinReq));
    fBssidPinReqFlag = 0;
    fBssidPinFixes = 0;
    fBssidPinBgReq = 0;
    fBgScanRoam = 0;
    fRoamReq = 0;
    fRoamReqCount = 0;
    memset(fCountryIE, 0, sizeof(fCountryIE));
    fCountrySrc = 0;
    fCountryUpdates = 0;
    fCountryIeHits = 0;
    fCountryUpdated = 0;
    memset(fOsCountry, 0, sizeof(fOsCountry));
    memset(fMt7925Country, 0, sizeof(fMt7925Country));
    fMt7925CountryPending = false;
    fMt7925CountryChanges = 0;
    fRegSaveOk = 0;
    memset(fRegSave, 0, sizeof(fRegSave));
    memset(fAwSave, 0, sizeof(fAwSave));
    fAwProbeVal = 0;
    fDmasdSaveExt0 = 0;
    fDmasdSaveSw = 0;
    fDmasdTick = 0;
    fDmasdState = 0;
    fArbAcSave[0] = fArbAcSave[1] = 0;
    fArbAcTick = 0;
    fArbAcState = 0;
    fArbAcLast = 0;
    fGloSave = 0;
    fGloTick = 0;
    fGloState = 0;
    fRegAddr = 0;
    fRegCount = 0;
    fRegWrVal = 0;
    for (int ri = 0; ri < 4; ri++) {
        fRegWrAddr[ri] = 0;
        fRegWrSave[ri] = 0;
        fRegWrTick[ri] = 0;
        fRegWrState[ri] = 0;
    }
    fRtsCheckTick = 0;
    fRtsFixCount = 0;
    fRxFiltCheckTick = 0;
    fRxFiltFixCount = 0;
    fRxDropOtherBss = 0;
    fRxDropNotMe = 0;
    fRxBudget = 64;
    fRxBudgetChg = 0;
    fRxPollMax = 256;
    fTxBaEnable = 1;
    fTxBaPortSeen = 0;
    memset(fTxBaActive, 0, sizeof(fTxBaActive));
    memset(fTxBaActReq, 0, sizeof(fTxBaActReq));
    memset(fTxBaStopReq, 0, sizeof(fTxBaStopReq));
    memset(fTxBaReqSsn, 0, sizeof(fTxBaReqSsn));
    memset(fTxBaReqWin, 0, sizeof(fTxBaReqWin));
    fTxBaLastRv = 0;
    fTxBaLastSt = 0;
    fTxBaLastTid = 0;
    fTxBaLastSsn = fTxBaLastWin = 0;
    gRxAccumTarget = 0;
    gRxAccumTimeoutUs = 0;
    gRxAccumMaxBatch = 0;
    gRxAccumFlushes = 0;
    gRxAccumChg = 0;
    gRxHoldTick = 0;
    ml_init(&gRxHold);
    fTxEapol = fRxEapol = fTxProt = fRxProt = fRxHwdec = fRxErrors = 0;
    memset(fTxEapolKind, 0, sizeof(fTxEapolKind));
    memset(fRxEapolKind, 0, sizeof(fRxEapolKind));
    fRunDataRx = fRunBeaconRx = fRunProtRx = 0;
    fRunMgmtOther = fRunCtlRx = 0;
    fRunBaseData = fRunBaseBeacon = fRunBaseProt = 0;
    fRunBaseMgmtOther = fRunBaseCtl = fRunBaseNotMe = fRunBaseObss = 0;
    fRunSnapLen = 0;
    fRunSnapValid = 0;
    fRunSnapFc[0] = fRunSnapFc[1] = 0;
    memset(fRunSnap, 0, sizeof(fRunSnap));
    fTxMgmtSnapLen = fRxAssocSnapLen = 0;
    memset(fTxMgmtSnap, 0, sizeof(fTxMgmtSnap));
    memset(fRxAssocSnap, 0, sizeof(fRxAssocSnap));
    fRxPendHigh = 0;
    fPollDurMax = fPollMcuDurMax = fPollRxDurMax = fIfInputDurMax = 0;
    fPollGapLast = fPollGapAvg = 0;
    fPollGapMaxS = 0;
    fPollGapB1 = fPollGapB2 = fPollGapB3 = fPollGapB4 = 0;
    fLastReportTick = 0;
    memset(fRxTid, 0, sizeof(fRxTid));
    memset(fRxTidAmpdu, 0, sizeof(fRxTidAmpdu));
    fRxQosData = fRxNonQosData = 0;
    fRxAggPpdu = fRxAggMpdu = fRxAggCur = fRxAggMax = 0;
    fRxAggLastTs = 0;
    fRxAggTsValid = 0;
    memset(fRxAggDeltaB, 0, sizeof(fRxAggDeltaB));
    fRxAggSameTs = 0;
    fQosAmsduBit = 0;
    memset(fRxRateVht80_2ss, 0, sizeof(fRxRateVht80_2ss));
    fRxRateVht80_2ssSgi = 0;
    fRxRateVhtOther = fRxRateHt = fRxRateLegacy = 0;
    fTxsPwr = 0;
    memset(fTxLatB, 0, sizeof(fTxLatB));

    /* --- attach the generic net80211 stack --- */
    if_attach(ifp);
    ieee80211_ifattach(ifp, getController());
    ieee80211_media_init(ifp);
    if (!(ic->ic_userflags & IEEE80211_F_NOVHT) &&
        (ic->ic_modecaps & (1 << IEEE80211_MODE_11AC)))
        ic->ic_flags |= IEEE80211_F_VHTON;
    fOrigNewstate = (void *)ic->ic_newstate;
    ic->ic_newstate = mtk_newstate_glue;
    ic->ic_ampdu_rx_start = mtk_ampdu_rx_start;
    ic->ic_ampdu_rx_stop = mtk_ampdu_rx_stop;
    ic->ic_ampdu_tx_start = mtk_ampdu_tx_start;
    ic->ic_ampdu_tx_stop = mtk_ampdu_tx_stop;
    ic->ic_bgscan_start = mtk_bgscan_start;
    fOrigSetKey = (void *)ic->ic_set_key;
    fOrigDeleteKey = (void *)ic->ic_delete_key;
    ic->ic_set_key = mtk_set_key_glue;
    ic->ic_delete_key = mtk_del_key_glue;

    /* P3 scan bring-up test (net80211 node tree now exists) */
#ifndef AIRPORT_WCL
    if (fScanReady)
        (void)mwxScanTest(ic, false);
#endif

    /*
     * P1: keep the default state machine (ic_newstate == ieee80211_newstate,
     * set by ieee80211_proto_attach) and the default node allocator. No scan
     * is started and enable() leaves ic_state at IEEE80211_S_INIT, so the
     * chip is never touched before the real HAL lands in P2.
     */

    fAttached = true;
    if (fHwType == MWX_HW_MT7925 && fMt7925BringupOnly && fMt7925PreInitOk)
        (void)mwx7925ScanTest(ic, false);
    XYLog("%s: net80211 attached (state %s, modecaps 0x%x, mac %02x:%02x:%02x:%02x:%02x:%02x)\n",
          __FUNCTION__, ieee80211_state_name[ic->ic_state], ic->ic_modecaps,
          ic->ic_myaddr[0], ic->ic_myaddr[1], ic->ic_myaddr[2],
          ic->ic_myaddr[3], ic->ic_myaddr[4], ic->ic_myaddr[5]);
    return true;
}

void MtkMwx::
detach(IOPCIDevice *device)
{
    XYLog("%s\n", __FUNCTION__);
    if (!fAttached)
        return;
    if (fIc != NULL) {
        struct _ifnet *ifp = &fIc->ic_if;
        ifp->if_flags &= ~IFF_UP;
        ieee80211_ifdetach(ifp);
        if_detach(ifp);
    }
    hwTeardown();
    fAttached = false;
}

IOReturn MtkMwx::
enable(IONetworkInterface *netif)
{
    XYLog("%s\n", __FUNCTION__);
    if (!fAttached || fIc == NULL)
        return kIOReturnNotReady;
    struct _ifnet *ifp = &fIc->ic_if;
    bool doEnable = false;

    /* P5 sleep/wake: serialize the wake-reconnect path against setPOWER /
     * IO80211 enable so two threads cannot both run the hw scan. */
    if (fTxLock != NULL)
        IOLockLock(fTxLock);
    if (!(ifp->if_flags & IFF_UP)) {
        ifp->if_flags |= IFF_UP;
        doEnable = true;
    }
    if (fTxLock != NULL)
        IOLockUnlock(fTxLock);
    if (!doEnable) {
        XYLog("%s: already up\n", __FUNCTION__);
        return kIOReturnSuccess;
    }
#ifdef AIRPORT_WCL
    bool wclMacSync = false;
    mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_RESET_BEGIN);
    /* Ref: Arxusion/AirportMtkWlan mwx_init_hw(): use the address the upper
     * layers set (macOS private Wi-Fi address) for net80211 TX and the
     * firmware vif (omac_addr), otherwise the AP/PTK know the factory MAC
     * while DHCP runs on the private one. */
    {
        uint8_t newmac[6];
        memcpy(newmac, fIc->ic_ac.ac_enaddr, 6);
        if ((newmac[0] | newmac[1] | newmac[2] | newmac[3] |
             newmac[4] | newmac[5]) != 0 &&
            memcmp(newmac, fIc->ic_myaddr, 6) != 0) {
            char ms[96];
            memcpy(fIc->ic_myaddr, newmac, 6);
            snprintf(ms, sizeof(ms),
                     "applied %02x:%02x:%02x:%02x:%02x:%02x",
                     newmac[0], newmac[1], newmac[2], newmac[3],
                     newmac[4], newmac[5]);
            hwProp("MtkMacSync", ms);
            noteEvent("MAC sync %02x%02x%02x%02x%02x%02x",
                      newmac[0], newmac[1], newmac[2],
                      newmac[3], newmac[4], newmac[5]);
            wclMacSync = true;
        }
    }
#endif
    /* P5 sleep/wake: recover firmware from PCI/system sleep before scanning.
     * Force a full firmware/hardware reinit instead of the fast hwResume()
     * path: after Wi-Fi power toggle / wake, the fast resume left RX/WTBL/BA
     * state inconsistent, so the AP accepted AUTH/ASSOC but the next
     * associations got DEAUTH reason 2 after ~3s (no EAPOL M1 seen) until
     * many retries/timeouts.  hwReinitFull() resets WFSYS/DMA, reloads the
     * firmware, rebuilds rings and clears fStaAdded/key/BA state like a cold
     * boot, while preserving the interface MAC via mcuUniAddDev(). */
    if (fSuspended) {
        /* Power-on/wake enable: suppress early missing-M1 retries until the
         * first link succeeds (see fPmWakeSession).  Cold-boot private-MAC
         * setHardwareAddress() also bounces disable()->enable(), but
         * fEverConnected is still false before the first connection, and
         * power-on can also trigger a MAC reconfig (random -> private MAC),
         * so use fEverConnected alone: no connection yet = cold boot. */
        fPmWakeSession = fEverConnected;
        int rvr = hwReinitFull();
        if (rvr != 0)
            rvr = hwResume();
        hwProp("MtkPmWake", rvr == 0 ? "ok-reinit" : "resume-failed");
        if (rvr == 0 && fHwType != MWX_HW_MT7925)
            macApplyRtsThresh("resume");
    }
#ifdef AIRPORT_WCL
    /* Re-program the vif address AFTER the firmware/DMA are awake: disable()
     * suspended the firmware (hwSuspend), so MCU commands issued before
     * hwResume() would time out and leave DEV_INFO/OMAC on the factory MAC
     * (auth/assoc responses to the private MAC then fail). */
    if (wclMacSync && fFwLoaded && !fSuspended &&
        !(fHwType == MWX_HW_MT7925 && fMt7925BringupOnly)) {
        int rvme = mcuSetMacEnable(0, 1);
        int rvoff = mcuUniAddDev(false);
        int rvon = mcuUniAddDev(true);
        int rvtx = mcuSetEdca(fIc);
        char md[160];
        snprintf(md, sizeof(md),
                 "me=%d off=%d on=%d st=0x%x edca=%d my=%02x:%02x:%02x:%02x:%02x:%02x",
                 rvme, rvoff, rvon, (unsigned)fAddDevStatus, rvtx,
                 fIc->ic_myaddr[0], fIc->ic_myaddr[1], fIc->ic_myaddr[2],
                 fIc->ic_myaddr[3], fIc->ic_myaddr[4], fIc->ic_myaddr[5]);
        hwProp("MtkMacReprog", md);
        noteEvent("MAC reprog me=%d off=%d on=%d st=0x%x",
                  rvme, rvoff, rvon, (unsigned)fAddDevStatus);
        XYLog("%s: mac reprog %s\n", __FUNCTION__, md);
    }
#endif
    /*
     * P3: interface up -> run one synchronous hw scan and feed results into
     * net80211; leave ic_state = SCAN so the bridge's setSCAN_REQ accepts
     * requests (ic_state > INIT) and getSCAN_RESULT can enumerate ic_tree.
     */
#ifndef AIRPORT_WCL
    if (fFwLoaded && fScanReady && fIc != NULL) {
        XYLog("%s: P3 initial scan on interface up\n", __FUNCTION__);
        (void)mwxScanTest(fIc, true);
        /* P4: pick strongest scanned BSS, switch channel, add STA, send AUTH.
         * Wait until Apple80211 has configured the target SSID/RSN via
         * setASSOCIATE; joining with ic_des_esslen==0 (config not ready yet)
         * corrupts the state machine and can end in a firmware coredump. */
        if (fScanReady && !fAuthTestDone && fMcuCoredump == 0 &&
            fIc->ic_des_esslen > 0)
            (void)mwxAuthTest(fIc);
    }
#endif
#ifdef AIRPORT_WCL
    if (fIc != NULL) {
        if (fFwLoaded && fScanReady) {
            /* WCL scan/join requests require the interface to be RUNNING
             * (same semantics as iwx/iwm device activate). */
            ifp->if_flags |= IFF_RUNNING;
            mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_READY);
        } else {
            ifp->if_flags &= ~(IFF_UP | IFF_RUNNING);
            mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_STOPPED);
        }
    }
#endif
    return kIOReturnSuccess;
}

void MtkMwx::
waitLeaveTx(const char *tag, uint32_t maxMs, uint32_t txsBefore,
            uint32_t mgmtBefore, uint32_t failBefore, uint32_t errBefore)
{
    if (!fDmaInited || fDmaTx.count == 0)
        return;
    uint32_t want = fTxMgmt - mgmtBefore;
    if (want == 0)
        want = 1;
    bool dmaOk = false;
    uint64_t t0 = mach_absolute_time();
    for (uint32_t i = 0; i < maxMs; i++) {
        uint32_t raw = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DMA_IDX);
        if (raw != 0xffffffffU && raw % fDmaTx.count == fDmaTx.prod)
            dmaOk = true;
        if (dmaOk && (fTxsCount - txsBefore) >= want)
            break;
        IOSleep(1);
    }
    uint64_t el = (mach_absolute_time() - t0) / 1000000ULL;
    uint32_t dt = fTxsCount - txsBefore;
    uint32_t dm = fTxMgmt - mgmtBefore;
    uint32_t df = fTxFail - failBefore;
    uint32_t de = fTxsErr - errBefore;
    char dg[192];
    snprintf(dg, sizeof(dg),
             "%s mgmt+%u fail+%u err+%u txs+%u/%u dma=%d %llums",
             tag ? tag : "LEAVE", (unsigned)dm, (unsigned)df,
             (unsigned)de, (unsigned)dt, (unsigned)want, dmaOk ? 1 : 0,
             (unsigned long long)el);
    noteEvent("%s", dg);
    hwProp("MtkLeaveTx", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
}

/*
 * System shutdown/restart leave (XNU systemWillShutdown -> controller):
 * send DISASSOC + DEAUTH while the STA is still associated (both ACKed in
 * ~1ms in RUN, same as power-off WCLleaveNetwork).  Without this the AP /
 * mesh controller kept our private MAC's old session and the next boot's
 * first several ASSOCs got no EAPOL M1 (AP DEAUTH r=2 after 3.1s, 8-11
 * cycles); a clean Wi-Fi power-off before reboot produced 0 stale cycles.
 */
void MtkMwx::
shutdownLeave()
{
    uint8_t bss[6];
    uint32_t txs0, mgmt0, fail0, err0;

    if (!fFwLoaded || !fDmaInited || fIc == NULL || fInReinit ||
        fSuspended || fMcuCoredump > 0 ||
        fIc->ic_opmode != IEEE80211_M_STA ||
        fIc->ic_state != IEEE80211_S_RUN || fIc->ic_bss == NULL ||
        fIc->ic_send_mgmt == NULL)
        return;
    memcpy(bss, fIc->ic_bss->ni_bssid, 6);
    noteEvent("SHUT leave b=%02x%02x%02x", bss[0], bss[1], bss[2]);
    markWclLeave();
    txs0 = fTxsCount; mgmt0 = fTxMgmt; fail0 = fTxFail; err0 = fTxsErr;
    (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                               IEEE80211_FC0_SUBTYPE_DISASSOC,
                               IEEE80211_REASON_ASSOC_LEAVE, 0);
    waitLeaveTx("SHUTDOWN dis", 80, txs0, mgmt0, fail0, err0);
    if (fTxsCount == txs0) {
        txs0 = fTxsCount; mgmt0 = fTxMgmt; fail0 = fTxFail; err0 = fTxsErr;
        (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                                   IEEE80211_FC0_SUBTYPE_DISASSOC,
                                   IEEE80211_REASON_ASSOC_LEAVE, 0);
        waitLeaveTx("SHUTDOWN dis2", 80, txs0, mgmt0, fail0, err0);
    }
    IOSleep(10);
    txs0 = fTxsCount; mgmt0 = fTxMgmt; fail0 = fTxFail; err0 = fTxsErr;
    (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                               IEEE80211_FC0_SUBTYPE_DEAUTH,
                               IEEE80211_REASON_AUTH_LEAVE, 0);
    waitLeaveTx("SHUTDOWN dea", 80, txs0, mgmt0, fail0, err0);
    if (fTxsCount == txs0) {
        txs0 = fTxsCount; mgmt0 = fTxMgmt; fail0 = fTxFail; err0 = fTxsErr;
        (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                                   IEEE80211_FC0_SUBTYPE_DEAUTH,
                                   IEEE80211_REASON_AUTH_LEAVE, 0);
        waitLeaveTx("SHUTDOWN dea2", 80, txs0, mgmt0, fail0, err0);
    }
}

IOReturn MtkMwx::
disable(IONetworkInterface *netif)
{
    XYLog("%s\n", __FUNCTION__);
    if (!fAttached || fIc == NULL)
        return kIOReturnSuccess;
    struct _ifnet *ifp = &fIc->ic_if;
    if (!(ifp->if_flags & IFF_UP)) {
        XYLog("%s: already down\n", __FUNCTION__);
        return kIOReturnSuccess;
    }
    /* Called by airportd after our recovery's DRIVER_STOPPED notification
     * while hwReinitFull() is still running on the recovery thread: never
     * touch MCU/hwSuspend concurrently; record the request and let recovery
     * finish, then airportd re-enables via enable(). */
    if (fInReinit) {
        noteEvent("DISABLE defer reinit");
        ifp->if_flags &= ~IFF_UP;
#ifdef AIRPORT_WCL
        ifp->if_flags &= ~IFF_RUNNING;
#endif
        fDeferDisable = true;
        return kIOReturnSuccess;
    }
    ifp->if_flags &= ~IFF_UP;
#ifdef AIRPORT_WCL
    ifp->if_flags &= ~IFF_RUNNING;
#endif
    /* P5 sleep/wake/power-off: abort any in-flight firmware scan/bgscan and
     * clear all deferred scan state so a stale SCAN_DONE deferral or queued
     * scanStartAsync cannot survive across suspend and post into IO80211
     * during the wake power transition. */
    if ((fBgScanActive || fScanActive) && fFwLoaded && fDmaInited &&
        fMcuCoredump == 0)
        (void)mcuHwScanCancel();
    fBgScanActive = 0;
    fBgScanReq = 0;
    fBgScanTick = 0;
    fBgScanEndTick = 0;
    fScanActive = false;
    fScanPending = false;
    fLinkDownPending = false;
    fScanStartTick = 0;
    fScanDoneCount = 0;
    fScanDoneEid = 0;
    fScanDoneLen = 0;
    fScanFastPending = false;
    fScanRestartReq = false;
    fScanTargetOnly = false;
    fScanTargetTried = false;
    fScanFastDone = false;
    fFastScanStreak = 0;
    fScanIdleTick = 0;
    fLastDeauthTick = 0;
    fPendingNsValid = false;
    if (fIc->ic_flags & (IEEE80211_F_BGSCAN | IEEE80211_F_ASCAN))
        fIc->ic_flags &= ~(IEEE80211_F_BGSCAN | IEEE80211_F_ASCAN);
    /* Power-off/sleep path: remember to re-scan and re-join when re-enabled
     * (airportd may not re-issue setASSOCIATE after wake/power toggle). */
    fReconnecting = true;
    fAuthTestDone = false;
    fAuthTestTries = 0;
    fAuthRetryTick = 0;
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (fAwdlPeerInstalled)
        (void)awdlPeerRemove();
#endif
    /* Tell the AP we are leaving while still associated/RUN before tearing
     * down TX/DMA.  A fast reboot/power-off otherwise leaves our private
     * MAC's STA/key session cached on the mesh node; the AP then stalls the
     * next 4-way handshake until its ~60s stale-session timeout (observed
     * boot reconnect delay).  Match OpenBSD mwx_stop: send DEAUTH reason
     * AUTH_LEAVE and give TX/DMA ~30ms to flush before hwSuspend(). */
    bool sentLeave = false;
    if (wclLeaveRecent()) {
        /* WCL leaveWCLNetwork() already sent DISASSOC+DEAUTH (both ACKed
         * with TXS 1/1 in ~1ms at power-off); a second DEAUTH after the AP
         * cleared our STA entry only adds ~180ms of no-TXS waits. */
        noteEvent("DISABLE leave skip wcl");
    } else if (fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
        fIc->ic_opmode == IEEE80211_M_STA && fFwLoaded && fDmaInited &&
        fMcuCoredump == 0) {
        uint8_t bss[6];
        memcpy(bss, fIc->ic_bss->ni_bssid, 6);
        uint32_t txs0 = fTxsCount;
        uint32_t mgmt0 = fTxMgmt;
        uint32_t fail0 = fTxFail;
        uint32_t err0 = fTxsErr;
        if (fIc->ic_send_mgmt != NULL)
            (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                                       IEEE80211_FC0_SUBTYPE_DEAUTH,
                                       IEEE80211_REASON_AUTH_LEAVE, 0);
        noteEvent("DISABLE leave bss=%02x%02x%02x%02x%02x%02x",
                  bss[0], bss[1], bss[2], bss[3], bss[4], bss[5]);
        XYLog("%s: sent leave DEAUTH to AP, waiting for TXS\n", __FUNCTION__);
        waitLeaveTx("DISABLE tx", 80, txs0, mgmt0, fail0, err0);
        if (fTxsCount == txs0 && fIc->ic_send_mgmt != NULL &&
            fIc->ic_state == IEEE80211_S_RUN) {
            /* Leave DEAUTH did not get a TXS report: retry once more so the
             * AP actually receives our leave (power-off/power-toggle path
             * sometimes saw txs+0/1 with the first frame). */
            uint32_t txs1 = fTxsCount;
            uint32_t mgmt1 = fTxMgmt;
            uint32_t fail1 = fTxFail;
            uint32_t err1 = fTxsErr;
            (void)(*fIc->ic_send_mgmt)(fIc, fIc->ic_bss,
                                       IEEE80211_FC0_SUBTYPE_DEAUTH,
                                       IEEE80211_REASON_AUTH_LEAVE, 0);
            waitLeaveTx("DISABLE tx2", 80, txs1, mgmt1, fail1, err1);
        }
        sentLeave = true;
    }
    if (fIc->ic_state != IEEE80211_S_INIT)
        ieee80211_new_state(fIc, IEEE80211_S_INIT, -1);
    (void)sentLeave;
    /* P5 sleep/wake/power-off: put firmware into hif-suspend and hand it
     * ownership so it survives PCI D3 and can be resumed by hwResume(). */
    (void)hwSuspend();
#ifdef AIRPORT_WCL
    if (fIc != NULL) {
        fIc->ic_wcl_scan_requested = false;
        fIc->ic_wcl_scan_active = false;
        fIc->ic_wcl_scan_restricted = false;
        fIc->ic_wcl_scan_ssid_length = 0;
        fIc->ic_wcl_join_requested = false;
        mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_STOPPED);
    }
#endif
    return kIOReturnSuccess;
}

struct ieee80211com *MtkMwx::
get80211Controller()
{
    if (fIc == NULL) {
        fIc = (struct ieee80211com *)IOMallocZero(sizeof(struct ieee80211com));
        if (fIc == NULL) {
            MTK_ERR("%s: failed to allocate ieee80211com\n", __FUNCTION__);
            return NULL;
        }
        fIc->ic_state = IEEE80211_S_INIT;
        fIc->ic_opmode = IEEE80211_M_STA;
    }
    return fIc;
}

MtkDriverInfo *MtkMwx::
getDriverInfo()
{
    return this;
}

MtkDriverController *MtkMwx::
getDriverController()
{
    return this;
}

void MtkMwx::
free()
{
    if (fRecoverCall != NULL) {
        thread_call_cancel(fRecoverCall);
        thread_call_free(fRecoverCall);
        fRecoverCall = NULL;
    }
    if (fShutdownLeaveCall != NULL) {
        thread_call_cancel(fShutdownLeaveCall);
        thread_call_free(fShutdownLeaveCall);
        fShutdownLeaveCall = NULL;
    }
    if (fTxLock != NULL) {
        IOLockFree(fTxLock);
        fTxLock = NULL;
    }
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
    if (fAwdlRxLock != NULL) {
        for (uint32_t qi = 0; qi < kAwdlRxQueueSize; qi++) {
            if (fAwdlRxQueue[qi].packet != NULL) {
                mbuf_freem(fAwdlRxQueue[qi].packet);
                fAwdlRxQueue[qi].packet = NULL;
            }
        }
        IOLockFree(fAwdlRxLock);
        fAwdlRxLock = NULL;
    }
#endif
    hwTeardown();
    if (fIc != NULL) {
        IOFree(fIc, sizeof(struct ieee80211com));
        fIc = NULL;
    }
    super::free();
}

// ---- MtkDriverInfo ----

const char *MtkMwx::
getFirmwareVersion()
{
    return fFwVer[0] ? fFwVer : kMtkStubFwVersion;
}

const char *MtkMwx::
getFirmwareName()
{
    return fFwLoaded ? mwxFwRamName(fHwType) : kMtkStubFwName;
}

const char *MtkMwx::
getFirmwareCountryCode()
{
    /* P8: report the 802.11d Country IE learned from the AP; fall back to
     * the stub "00" until one is seen. */
    if (fCountryIE[0] != '\0')
        return fCountryIE;
    return kMtkStubCountryCode;
}

/* P10-4m: OS/WCL setCOUNTRY_CODE -> remember normalized alpha-2; MT7925
 * re-applies domain + CLC/SKU from pollRxMt7925 once it is safe. */
void MtkMwx::
setCountryCode(const char *cc)
{
    uint8_t norm[2];

    if (cc == NULL || !mwx7925PwrNormalizeCountry(cc, norm))
        return;
    if (fOsCountry[0] == (char)norm[0] && fOsCountry[1] == (char)norm[1])
        return;
    fOsCountry[0] = (char)norm[0];
    fOsCountry[1] = (char)norm[1];
    fOsCountry[2] = '\0';
    if (fHwType == MWX_HW_MT7925)
        fMt7925CountryPending = true;
}

int16_t MtkMwx::
getBSSNoise()
{
    return -95;
}

bool MtkMwx::
is5GBandSupport()
{
    return true;
}

bool MtkMwx::
isMT7922()
{
    return fHwType == MWX_HW_MT7922;
}

#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
/* Minimal AWDL HAL engine (Stage 2, incremental): home-channel AWDL on the
 * associated social channel (149 on 5 GHz Home), raw TX on HW_BSSID_1 and RX
 * dispatch to MtkAWDLInterface. Offchannel visits/WTBL peer BA come later. */
static bool
mtkAwdlChanAllowed(struct ieee80211com *ic, uint8_t ch)
{
    if (ic == NULL || ch == 0 || ch > IEEE80211_CHAN_MAX)
        return false;
    const struct ieee80211_channel *c = &ic->ic_channels[ch];
    const unsigned want = (ch == 6) ? 2437U : (5000U + 5U * ch);
    return c->ic_freq == want &&
           !(c->ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_PASSIVE));
}

/* AWDL maximum advertised bandwidth (reference default 80 MHz, overridable
 * with amtk_awdl_bw=20/40/80 for A/B testing). */
static uint8_t
mtkAwdlMaxBw(void)
{
    static int cached = -1;
    if (cached < 0) {
        int v = 80;
        (void)PE_parse_boot_argn("amtk_awdl_bw", &v, sizeof(v));
        cached = (v <= 20) ? 20 : (v <= 40 ? 40 : 80);
    }
    return (uint8_t)cached;
}

/* Associated operating bandwidth (20/40/80 MHz, AWDL capped at 80 like the
 * reference mwx_awdl_associated_width/clampWidth path).  The host uses this
 * for TLV 18 opclass selection: ch149 at 80 MHz must advertise OpClass 128
 * (not 124 = 20 MHz), matching iPhone AWDL social-channel schedules. */
static uint8_t
mtkAwdlRadioWidth(struct ieee80211com *ic)
{
    const uint8_t cap = mtkAwdlMaxBw();
    uint8_t width = 20;
    if (ic != NULL && ic->ic_bss != NULL && ic->ic_bss->ni_chan != NULL) {
        const struct ieee80211_node *ni = ic->ic_bss;
        const struct ieee80211_channel *chan = ni->ni_chan;
        if (chan->ic_center_freq1 != 0 && chan->ic_center_freq1 != chan->ic_freq) {
            if (ni->ni_chw == IEEE80211_CHAN_WIDTH_160 ||
                ni->ni_chw == IEEE80211_CHAN_WIDTH_80)
                width = 80;
            else if (ni->ni_chw == IEEE80211_CHAN_WIDTH_40)
                width = 40;
        }
    }
    if (width > cap)
        width = cap;
    return width;
}

bool MtkMwx::
awdlEngineReady()
{
    /* MT7922 AWDL radio engine entry. Guard in AirportMtk7922::start() still
     * requires ABI match + -mtkawdl=1 before arming. */
    if (fAwdlRateIdx < 0) {
        int idx = 2; /* 24 Mbps OFDM default for unicast AWDL data */
        PE_parse_boot_argn("amtk_awdl_rate", &idx, sizeof(idx));
        if (idx < 0) idx = 0;
        if (idx > 10) idx = 10;
        fAwdlRateIdx = idx;
    }
    return fHwType == MWX_HW_MT7922;
}

uint8_t MtkMwx::
getAwdlChannel(bool &allowed, uint8_t *visitHome, uint8_t *windowChannel)
{
    allowed = false;
    if (visitHome) *visitHome = 0;
    if (windowChannel) *windowChannel = 0;
    if (!fFwLoaded || fIc == NULL)
        return 0;
    struct ieee80211com *ic = fIc;
    if (ic->ic_state != IEEE80211_S_RUN || ic->ic_bss == NULL ||
        ic->ic_bss->ni_chan == NULL || ic->ic_bss->ni_chan == IEEE80211_CHAN_ANYC)
        return 0;
    const struct ieee80211_channel *ch = ic->ic_bss->ni_chan;
    unsigned idx = ieee80211_chan2ieee(ic, ch);
    if (idx == 0 || idx > 196)
        return 0;
    uint8_t channel = (uint8_t)idx;
    bool ok = ItlAWDL::fixedScheduleChannel(channel) &&
              !(ch->ic_flags & (IEEE80211_CHAN_PASSIVE | IEEE80211_CHAN_DFS));
    allowed = ok;
    if (windowChannel) *windowChannel = channel;
    static bool diagValid = false;
    static uint8_t diagChannel = 0;
    static bool diagAllowed = false;
    static uint8_t diagBw = 0;
    const uint8_t bw = mtkAwdlRadioWidth(ic);
    if (!diagValid || diagChannel != channel || diagAllowed != ok || diagBw != bw) {
        diagValid = true;
        diagChannel = channel;
        diagAllowed = ok;
        diagBw = bw;
        char dg[96];
        snprintf(dg, sizeof(dg), "ch=%u allowed=%d state=%d bw=%u", channel, ok ? 1 : 0,
                 (int)ic->ic_state, bw);
        hwProp("MtkAwdlHal", dg);
    }
    return channel;
}

void MtkMwx::
serviceAwdlSlots(const uint8_t *slots, const MtkAwdl::VisitIntent *intent)
{
    (void)intent;
    static bool diagValid = false;
    static bool diagPresent = false;
    static uint8_t diagSlots[16] = {};
    const bool present = slots != NULL;
    bool changed = !diagValid || present != diagPresent;
    if (present && !changed)
        changed = memcmp(diagSlots, slots, sizeof(diagSlots)) != 0;
    if (!changed)
        return;
    diagValid = true;
    diagPresent = present;
    if (present)
        memcpy(diagSlots, slots, sizeof(diagSlots));
    else
        memset(diagSlots, 0, sizeof(diagSlots));
    char dg[128];
    if (present)
        snprintf(dg, sizeof(dg),
                 "present=1 slots=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
                 diagSlots[0], diagSlots[1], diagSlots[2], diagSlots[3],
                 diagSlots[4], diagSlots[5], diagSlots[6], diagSlots[7],
                 diagSlots[8], diagSlots[9], diagSlots[10], diagSlots[11],
                 diagSlots[12], diagSlots[13], diagSlots[14], diagSlots[15]);
    else
        snprintf(dg, sizeof(dg), "present=0");
    hwProp("MtkAwdlSlots", dg);
}

/* ---- AWDL peer BSS (bss_idx=1) + STA/WTBL (WCID 14) setup ----
 * Ported from reference MwxAwdlPeer::makeBssRequest / makeRlmRequest /
 * buildStationRequest (AP-role BSS on HW_BSSID_1, peer STA role WCID 14,
 * VHT 20 MHz 2SS, WTBL generic/rx/hdr_trans/ht/vht/smps). */

int MtkMwx::
awdlPeerSendBss(const uint8_t *mac, uint8_t channel, bool enable)
{
    struct {
        uint8_t index, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t active, omac_idx, hw_bss_idx, band_idx;
            uint32_t conn_type;
            uint8_t conn_state, wmm_idx;
            uint8_t bssid[6];
            uint16_t bmc_tx_wlan_idx;
            uint16_t bcn_interval;
            uint8_t dtim_period, phymode;
            uint16_t sta_idx;
            uint16_t nonht_basic_phy;
            uint8_t phymode_ext, pad2;
        } __attribute__((packed)) basic;
    } __attribute__((packed)) req;
    uint32_t st = 0;
    int rv;

    if (!fFwLoaded || !fDmaInited || mac == NULL)
        return EIO;
    memset(&req, 0, sizeof(req));
    req.index = HW_BSSID_1;
    req.basic.tag = htole16(UNI_BSS_INFO_BASIC);
    req.basic.len = htole16((uint16_t)sizeof(req.basic));
    req.basic.active = enable ? 1 : 0;
    req.basic.omac_idx = HW_BSSID_1;
    req.basic.hw_bss_idx = HW_BSSID_1;
    req.basic.band_idx = 0;
    req.basic.conn_type = htole32(STA_TYPE_AP | NETWORK_INFRA);
    /* UNI_BSS_INFO_BASIC conn_state: 0 = CONNECTED, 1 = DISCONNECTED. */
    req.basic.conn_state = enable ? 0 : 1;
    req.basic.wmm_idx = 0;
    memcpy(req.basic.bssid, mac, 6);
    req.basic.bmc_tx_wlan_idx = htole16(MWX_WTBL_RESERVED - 1);
    if (enable) {
        req.basic.bcn_interval = htole16(100);
        req.basic.dtim_period = 1;
    }
    req.basic.phymode = (channel >= 36) ? 0x31 : 0x0e;
    req.basic.sta_idx = htole16(MWX_WTBL_RESERVED - 1);
    req.basic.nonht_basic_phy = htole16((channel >= 36) ?
        PHY_TYPE_BIT_OFDM : (PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP));
    req.basic.phymode_ext = 0;
    rv = mcuSendWaitStatusT(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st, 500);
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

int MtkMwx::
awdlPeerSendRlm(uint8_t channel)
{
    struct {
        uint8_t index, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t control_channel, center_channel, center_channel2, bandwidth;
            uint8_t tx_streams, rx_streams, short_slot, ht_op_info;
            uint8_t secondary_offset, band, rsv[2];
        } __attribute__((packed)) rlm;
    } __attribute__((packed)) req;
    uint32_t st = 0;
    uint8_t streams;
    int rv;

    if (!fFwLoaded || !fDmaInited || channel == 0)
        return EIO;
    streams = (fNicNss >= 2) ? 2 : 1;
    memset(&req, 0, sizeof(req));
    req.index = HW_BSSID_1;
    req.rlm.tag = htole16(UNI_BSS_INFO_RLM);
    req.rlm.len = htole16((uint16_t)sizeof(req.rlm));
    req.rlm.control_channel = channel;
    req.rlm.center_channel = channel;
    req.rlm.center_channel2 = 0;
    req.rlm.bandwidth = CMD_CBW_20MHZ;
    req.rlm.tx_streams = streams;
    req.rlm.rx_streams = streams;
    req.rlm.short_slot = 1;
    req.rlm.ht_op_info = 0;
    req.rlm.secondary_offset = 0;
    req.rlm.band = (channel >= 36) ? 1 : 0;
    rv = mcuSendWaitStatusT(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st, 500);
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

int MtkMwx::
awdlPeerSendSta(const uint8_t *mac, uint8_t channel, int stage)
{
    uint8_t buf[1024];
    uint8_t hdr_buf[sizeof(struct mtk_sta_req_hdr)];
    struct mtk_sta_req_hdr *hdr;
    size_t off;
    uint16_t tlvnum = 0, wnum = 0;
    const bool enable = (stage != 2);
    const bool create = (stage == 0);
    const bool associate = (stage == 1);
    const bool vht = (channel >= 36);
    const bool two = (fNicNss >= 2);
    struct mtk_sta_rec_basic *basic;
    struct mtk_sta_rec_phy *phy;
    struct mtk_sta_rec_ra_info *ra;
    struct mtk_sta_rec_ht *ht;
    struct mtk_sta_rec_vht *vhtr;
    struct mtk_sta_rec_state *state;
    struct mtk_sta_rec_wtbl *wtbl;
    uint32_t st = 0;
    int rv;

    if (!fFwLoaded || !fDmaInited || mac == NULL || channel == 0)
        return EIO;
    memset(buf, 0, sizeof(buf));
    hdr = (struct mtk_sta_req_hdr *)buf;
    off = sizeof(*hdr);

    basic = (struct mtk_sta_rec_basic *)mtk_append_tlv(buf, &off, sizeof(buf),
        STA_REC_BASIC, sizeof(*basic), &tlvnum);
    if (basic == NULL)
        return ENOSPC;
    /* AP-role BSS (STA_TYPE_AP) -> peer uses STA role (STA_TYPE_STA). */
    basic->conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
    basic->conn_state = enable ? CONN_STATE_PORT_SECURE : CONN_STATE_DISCONNECT;
    basic->qos = enable ? 1 : 0;
    basic->aid = htole16(enable ? 1 : 0);
    memcpy(basic->peer_addr, mac, 6);
    basic->extra_info = htole16(EXTRA_INFO_VER | (create ? EXTRA_INFO_NEW : 0));

    if (enable) {
        phy = (struct mtk_sta_rec_phy *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_PHY, sizeof(*phy), &tlvnum);
        if (phy == NULL)
            return ENOSPC;
        phy->basic_rate = htole16(0x0150);
        phy->phy_type = PHY_TYPE_BIT_HT | PHY_TYPE_BIT_OFDM | PHY_TYPE_BIT_VHT;
        phy->ampdu = 0x1b;
        phy->rts_policy = 0;
        phy->rcpi = 0xdc;

        ra = (struct mtk_sta_rec_ra_info *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_RA, sizeof(*ra), &tlvnum);
        if (ra == NULL)
            return ENOSPC;
        ra->legacy = htole16(RA_LEGACY_OFDM);
        ra->rx_mcs_bitmask[0] = 0xff;
        ra->rx_mcs_bitmask[1] = two ? 0xff : 0;

        ht = (struct mtk_sta_rec_ht *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_HT, sizeof(*ht), &tlvnum);
        if (ht == NULL)
            return ENOSPC;
        ht->ht_cap = htole16(0x0001 | 0x000c | 0x0020);

        vhtr = (struct mtk_sta_rec_vht *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_VHT, sizeof(*vhtr), &tlvnum);
        if (vhtr == NULL)
            return ENOSPC;
        vhtr->vht_cap = htole32((1u << 4) | (7u << 23));
        vhtr->vht_rx_mcs_map = htole16(two ? 0xfff5 : 0xfffd);
        vhtr->vht_tx_mcs_map = htole16(two ? 0xfff5 : 0xfffd);

        state = (struct mtk_sta_rec_state *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_STATE, sizeof(*state), &tlvnum);
        if (state == NULL)
            return ENOSPC;
        state->state = associate ? 2 : 0;
        state->vht_opmode = (associate && vht) ? (uint8_t)(CMD_CBW_20MHZ | (two ? 0x10 : 0)) : 0;
    }

    if (!associate) {
        size_t wstart = off;
        wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off, sizeof(buf),
            STA_REC_WTBL, sizeof(*wtbl), &tlvnum);
        if (wtbl == NULL)
            return ENOSPC;
        wtbl->wlan_idx_lo = (uint8_t)((MWX_WTBL_STA - 1) & 0xff);
        wtbl->wlan_idx_hi = (uint8_t)((MWX_WTBL_STA - 1) >> 8);
        wtbl->operation = WTBL_RESET_AND_SET;
        if (enable) {
            struct mtk_wtbl_generic *gen;
            struct mtk_wtbl_rx *wrx;
            struct mtk_wtbl_hdr_trans *htr;
            struct mtk_wtbl_ht *wht;
            struct mtk_wtbl_vht *wvht;
            struct mtk_wtbl_smps *smps;
            gen = (struct mtk_wtbl_generic *)mtk_append_tlv(buf, &off, sizeof(buf),
                WTBL_GENERIC, sizeof(*gen), &wnum);
            if (gen == NULL)
                return ENOSPC;
            memcpy(gen->peer_addr, mac, 6);
            gen->muar_idx = HW_BSSID_1;
            gen->qos = 1;
            wrx = (struct mtk_wtbl_rx *)mtk_append_tlv(buf, &off, sizeof(buf),
                WTBL_RX, sizeof(*wrx), &wnum);
            if (wrx == NULL)
                return ENOSPC;
            wrx->rca1 = 1; wrx->rca2 = 1; wrx->rv = 1;
            htr = (struct mtk_wtbl_hdr_trans *)mtk_append_tlv(buf, &off, sizeof(buf),
                WTBL_HDR_TRANS, sizeof(*htr), &wnum);
            if (htr == NULL)
                return ENOSPC;
            htr->no_rx_trans = 1;
            wht = (struct mtk_wtbl_ht *)mtk_append_tlv(buf, &off, sizeof(buf),
                WTBL_HT, sizeof(*wht), &wnum);
            if (wht == NULL)
                return ENOSPC;
            wht->ht = 1;
            wht->ldpc = 1;
            wht->af = vht ? 7 : 3;
            wht->mm = 6;
            if (vht) {
                wvht = (struct mtk_wtbl_vht *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_VHT, sizeof(*wvht), &wnum);
                if (wvht == NULL)
                    return ENOSPC;
                wvht->vht = 1;
                wvht->ldpc = 1;
            }
            smps = (struct mtk_wtbl_smps *)mtk_append_tlv(buf, &off, sizeof(buf),
                WTBL_SMPS, sizeof(*smps), &wnum);
            if (smps == NULL)
                return ENOSPC;
        }
        wtbl->tlv_num = htole16(wnum);
        wtbl->h.len = htole16((uint16_t)(off - wstart));
    }

    hdr = (struct mtk_sta_req_hdr *)hdr_buf;
    memset(hdr, 0, sizeof(*hdr));
    hdr->bss_idx = HW_BSSID_1;
    hdr->wlan_idx_lo = (uint8_t)((MWX_WTBL_STA - 1) & 0xff);
    hdr->wlan_idx_hi = (uint8_t)((MWX_WTBL_STA - 1) >> 8);
    hdr->tlv_num = htole16(tlvnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = HW_BSSID_1;
    memcpy(buf, hdr_buf, sizeof(*hdr));
    rv = mcuSendWaitStatusT(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st, 500);
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

int MtkMwx::
awdlPeerInstall(const uint8_t *mac, uint8_t channel)
{
    uint32_t zero[2] = {0, 0};
    int rv;
    char dg[160];

    if (!fFwLoaded || !fDmaInited || fIc == NULL || fIc->ic_state != IEEE80211_S_RUN ||
        !fAwdlDevActive || mac == NULL || channel == 0 ||
        fScanActive || fBgScanActive)
        return EIO;
    if ((mac[0] & 1) || memcmp(mac, zero, 6) == 0 || memcmp(mac, fAwdlMac, 6) == 0)
        return EINVAL;
    if (fAwdlPeerInstalled && fAwdlPeerChannel == channel &&
        memcmp(fAwdlPeerMac, mac, 6) == 0)
        return 0;
    if (fAwdlPeerInstalled)
        (void)awdlPeerRemove();
    rv = awdlPeerSendBss(mac, channel, true);
    if (rv == 0)
        rv = awdlPeerSendRlm(channel);
    if (rv == 0)
        rv = awdlPeerSendSta(mac, channel, 0);
    if (rv == 0) {
        rv = awdlPeerSendSta(mac, channel, 1);
        if (rv != 0) {
            (void)awdlPeerSendSta(mac, channel, 2);
            (void)awdlPeerSendBss(mac, channel, false);
        }
    } else {
        (void)awdlPeerSendBss(mac, channel, false);
    }
    if (rv == 0) {
        memcpy(fAwdlPeerMac, mac, 6);
        fAwdlPeerChannel = channel;
        fAwdlPeerInstalled = true;
        snprintf(dg, sizeof(dg), "on mac=%02x:%02x:%02x:%02x:%02x:%02x ch=%u wcid=14 rv=0",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], channel);
    } else {
        snprintf(dg, sizeof(dg), "fail mac=%02x:%02x:%02x:%02x:%02x:%02x ch=%u rv=%d",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], channel, rv);
    }
    hwProp("MtkAwdlPeer", dg);
    return rv;
}

int MtkMwx::
awdlPeerRemove(void)
{
    int r1 = 0, r2 = 0;
    char dg[128];

    if (!fAwdlPeerInstalled)
        return 0;
    if (fFwLoaded && fDmaInited && !fSuspended) {
        r1 = awdlPeerSendSta(fAwdlPeerMac, fAwdlPeerChannel, 2);
        r2 = awdlPeerSendBss(fAwdlPeerMac, fAwdlPeerChannel, false);
    }
    snprintf(dg, sizeof(dg), "off mac=%02x:%02x:%02x:%02x:%02x:%02x ch=%u staRv=%d bssRv=%d",
             fAwdlPeerMac[0], fAwdlPeerMac[1], fAwdlPeerMac[2],
             fAwdlPeerMac[3], fAwdlPeerMac[4], fAwdlPeerMac[5],
             fAwdlPeerChannel, r1, r2);
    hwProp("MtkAwdlPeer", dg);
    memset(fAwdlPeerMac, 0, sizeof(fAwdlPeerMac));
    fAwdlPeerChannel = 0;
    fAwdlPeerInstalled = false;
    return (r1 || r2) ? EIO : 0;
}

/* Queue one raw 802.11 frame on the data TX ring for AWDL (HW_BSSID_1).
 * Fixed 6 Mbps OFDM, WTBL 19 (BSS entry) until peer WCID 14 setup lands. */
int MtkMwx::
mwxAwdlTxRaw(const uint8_t *bytes, size_t length, bool doorbell)
{
    const size_t kSlotBuf = 2560;
    struct mtk_txwi_hdr *tx;
    struct mtk_mwx_desc *d;
    const struct ieee80211_frame *wh;
    MwxDmaBuf *b;
    size_t size;
    uint32_t idx, used, v0, v1, v2, v3, v5, v6, v7, rate;
    uint16_t pid, seq;
    uint8_t type_raw, type, subtype, hdrlen, q_idx = 3, tx_tid = 0;
    uint8_t fc0, fc1;
    bool is_data, multicast;

    if (bytes == NULL || !fDmaInited || fDmaTx.desc.vaddr == NULL || fTxSlots == NULL)
        return EIO;
    if (length < 24 || length > 2304)
        return EINVAL;
    size = sizeof(struct mtk_txwi_hdr) + length;
    if (size > kSlotBuf)
        return EINVAL;

    if (fTxLock != NULL)
        IOLockLock(fTxLock);
    txDataReclaim();
    used = (fDmaTx.prod + fDmaTx.count - fDmaTx.cons) % fDmaTx.count;
    if (used >= fDmaTx.count - 2) {
        if (fTxLock != NULL)
            IOLockUnlock(fTxLock);
        return EBUSY;
    }
    idx = fDmaTx.prod;
    b = &fTxSlots[idx];
    if (b->vaddr == NULL && !dmaAlloc(b, kSlotBuf, 16)) {
        if (fTxLock != NULL)
            IOLockUnlock(fTxLock);
        return ENOMEM;
    }
    memcpy((uint8_t *)b->vaddr + sizeof(struct mtk_txwi_hdr), bytes, length);
    wh = (const struct ieee80211_frame *)((const uint8_t *)b->vaddr + sizeof(struct mtk_txwi_hdr));
    fc0 = wh->i_fc[0];
    fc1 = wh->i_fc[1];
    type_raw = fc0 & IEEE80211_FC0_TYPE_MASK;
    type = type_raw >> IEEE80211_FC0_TYPE_SHIFT;
    subtype = (fc0 & IEEE80211_FC0_SUBTYPE_MASK) >> IEEE80211_FC0_SUBTYPE_SHIFT;
    is_data = (type_raw == IEEE80211_FC0_TYPE_DATA);
    multicast = IEEE80211_IS_MULTICAST(wh->i_addr1) ? true : false;
    hdrlen = (type_raw == IEEE80211_FC0_TYPE_CTL) ?
             (uint8_t)sizeof(struct ieee80211_frame_min) : (uint8_t)ieee80211_get_hdrlen(wh);
    if (hdrlen == 0 || hdrlen > length) {
        if (fTxLock != NULL)
            IOLockUnlock(fTxLock);
        return EINVAL;
    }
    if (is_data && (fc0 & IEEE80211_FC0_SUBTYPE_MASK) == IEEE80211_FC0_SUBTYPE_QOS)
        tx_tid = (uint8_t)(*((const uint16_t *)((const uint8_t *)wh + 24)) & 0x0f);
    if (is_data) {
        switch (tx_tid) {
        case 1: case 2: q_idx = 0; break;
        case 4: case 5: q_idx = 2; break;
        case 6: case 7: q_idx = 3; break;
        default: q_idx = 1; break;
        }
    }
    pid = (uint16_t)(MT_PACKET_ID_FIRST + (++fTxSeq % 125));
    const bool awdlTxsSample = (fTxSeq % 16) == 0;
    if (awdlTxsSample)
        pid = 0x7d; /* dedicated AWDL TXS sample PID */
    seq = (uint16_t)(((uint32_t)bytes[22] | ((uint32_t)bytes[23] << 8)) >> 4);
    rate = (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | 11;
    if (is_data && !multicast) {
        /* Unicast AWDL data: configurable rung (amtk_awdl_rate 0..10):
         * 0..5 = OFDM 6/12/24/36/48/54 Mbps;
         * 6 = HT 1SS MCS7 20MHz; 7 = VHT 1SS MCS8;
         * 8/9/10 = VHT 2SS MCS5/MCS7/MCS8 20MHz (default 2 = 24 Mbps).
         * Announcements/group data stay at robust 6 Mbps OFDM. */
        static const uint8_t rateIdxToHw[6] = {11, 10, 9, 13, 8, 12};
        int ridx = fAwdlRateIdx;
        if (ridx < 0 || ridx > 10)
            ridx = 2;
        if (ridx <= 5) {
            rate = (MT_PHY_TYPE_OFDM << MT_TX_RATE_MODE_SHIFT) | rateIdxToHw[ridx];
        } else if (ridx == 6) {
            rate = (MT_PHY_TYPE_HT << MT_TX_RATE_MODE_SHIFT) | 7;
        } else if (ridx == 7) {
            rate = (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 8;
        } else if (ridx == 8) {
            rate = (1U << MT_TX_RATE_NSS_SHIFT) |
                   (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 5;
        } else if (ridx == 9) {
            rate = (1U << MT_TX_RATE_NSS_SHIFT) |
                   (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 7;
        } else {
            rate = (1U << MT_TX_RATE_NSS_SHIFT) |
                   (MT_PHY_TYPE_VHT << MT_TX_RATE_MODE_SHIFT) | 8;
        }
    }
    v0 = ((uint32_t)(length + MT_TXD_SIZE) & MT_TXD0_TX_BYTES_MASK) |
         MT_TX_TYPE_CT | MT_TXD0_Q_IDX(q_idx);
    {
        uint16_t tx_wcid = MWX_WTBL_RESERVED;
        if (is_data && !multicast && fAwdlPeerInstalled &&
            memcmp(wh->i_addr1, fAwdlPeerMac, 6) == 0)
            tx_wcid = (uint16_t)(MWX_WTBL_STA - 1);
        v1 = MT_TXD1_LONG_FORMAT | (tx_wcid & MT_TXD1_WLAN_IDX_MASK) |
             MT_HDR_FORMAT_802_11 | MT_TXD1_HDR_INFO(hdrlen / 2) | MT_TXD1_TID(tx_tid);
    }
    if (fAwdlDevActive)
        v1 = (v1 & ~MT_TXD1_OWN_MAC_MASK) |
             ((1U << MT_TXD1_OWN_MAC_SHIFT) & MT_TXD1_OWN_MAC_MASK); /* HW_BSSID_1 */
    v2 = MT_TXD2_FRAME_TYPE(type) | MT_TXD2_SUB_TYPE(subtype) |
         MT_TXD2_FIX_RATE | MT_TXD2_HTC_VLD;
    if (multicast)
        v2 |= MT_TXD2_MULTICAST;
    v3 = MT_TXD3_BA_DISABLE | MT_TXD3_SN_VALID |
         (((uint32_t)seq & 0x0fff) << 16);
    if (multicast || !is_data)
        v3 |= MT_TXD3_NO_ACK;
    v3 |= ((is_data && !multicast) ? 7u : 1u) << MT_TXD3_REM_TX_COUNT_SHIFT;
    v5 = ((uint32_t)pid & MT_TXD5_PID);
    if (awdlTxsSample)
        v5 |= MT_TXD5_TX_STATUS_HOST;
    v6 = MT_TXD6_FIXED_BW |
         ((rate << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK);
    if (is_data && !multicast &&
        ((rate & MT_TX_RATE_MODE_MASK) >> MT_TX_RATE_MODE_SHIFT) == MT_PHY_TYPE_VHT)
        v6 |= MT_TXD6_LDPC; /* VHT 20MHz fixed rate, matching reference */
    v7 = MT_TXD7_TYPE(type) | MT_TXD7_SUB_TYPE(subtype);

    tx = (struct mtk_txwi_hdr *)b->vaddr;
    memset(tx, 0, sizeof(*tx));
    tx->txwi[0] = htole32(v0);
    tx->txwi[1] = htole32(v1);
    tx->txwi[2] = htole32(v2);
    tx->txwi[3] = htole32(v3);
    tx->txwi[4] = 0;
    tx->txwi[5] = htole32(v5);
    tx->txwi[6] = htole32(v6);
    tx->txwi[7] = htole32(v7);
    tx->msdu_id[0] = htole16((uint16_t)(pid | MT_MSDU_ID_VALID));
    tx->ptr[0].buf0 = htole32((uint32_t)(b->paddr + sizeof(struct mtk_txwi_hdr)));
    tx->ptr[0].len0 = htole16((uint16_t)(length | MT_TXD_LEN_LAST));
    tx->ptr[0].len1 = 0;
    tx->ptr[0].buf1 = 0;
    __sync_synchronize();

    d = (struct mtk_mwx_desc *)fDmaTx.desc.vaddr;
    d[idx].buf0 = (uint32_t)b->paddr;
    d[idx].buf1 = 0;
    d[idx].info = 0;
    d[idx].ctrl = htole32(MT_DMA_CTL_SD_LEN0((uint32_t)sizeof(struct mtk_txwi_hdr)) |
                          MT_DMA_CTL_LAST_SEC0);
    __sync_synchronize();
    fDmaTx.prod = (idx + 1) % fDmaTx.count;
    if (doorbell)
        regWrite(MT_TX_DATA_RING_BASE + MT_DMA_CPU_IDX, fDmaTx.prod);
    if (fTxLock != NULL)
        IOLockUnlock(fTxLock);
    return 0;
}

IOReturn MtkMwx::
transmitAwdlAnnouncement(const uint8_t *bytes, size_t length, MtkAwdl::TxKind kind,
                         uint8_t channel, bool doorbell)
{
    bool allowed = false;
    const uint8_t cur = getAwdlChannel(allowed);
    if (!allowed || cur == 0 || cur != channel) {
        if (kind == MtkAwdl::TxKind::Data || kind == MtkAwdl::TxKind::DataBaEligible ||
            kind == MtkAwdl::TxKind::GroupData)
            fAwdlTxDataFail++;
        else
            fAwdlTxAnnFail++;
        return kIOReturnNotReady;
    }
    if (bytes == NULL || length < 24 || length > 2304)
        return kIOReturnBadArgument;
    if (fScanActive || fBgScanActive)
        return kIOReturnBusy;
    if ((kind == MtkAwdl::TxKind::Data || kind == MtkAwdl::TxKind::DataBaEligible ||
         kind == MtkAwdl::TxKind::GroupData) && bytes != NULL && length >= 24 &&
        !IEEE80211_IS_MULTICAST(bytes + 4)) {
        if (!fAwdlPeerInstalled || fAwdlPeerChannel != channel ||
            memcmp(fAwdlPeerMac, bytes + 4, 6) != 0) {
            (void)awdlPeerInstall(bytes + 4, channel);
        }
    }
    const int rv = mwxAwdlTxRaw(bytes, length, doorbell);
    if (rv == EBUSY) {
        fAwdlTxBusy++;
        return kIOReturnBusy;
    }
    if (rv != 0) {
        if (kind == MtkAwdl::TxKind::Data || kind == MtkAwdl::TxKind::DataBaEligible ||
            kind == MtkAwdl::TxKind::GroupData)
            fAwdlTxDataFail++;
        else
            fAwdlTxAnnFail++;
        return kIOReturnIOError;
    }
    if (kind == MtkAwdl::TxKind::Data || kind == MtkAwdl::TxKind::DataBaEligible ||
        kind == MtkAwdl::TxKind::GroupData) {
        fAwdlTxDataOk++;
    } else {
        fAwdlTxAnnOk++;
        if (kind == MtkAwdl::TxKind::Service || kind == MtkAwdl::TxKind::VerifiedService)
            fAwdlTxSvcOk++;
        if (kind == MtkAwdl::TxKind::VerifiedService)
            fAwdlTxVerifiedSvcOk++;
    }
    return kIOReturnSuccess;
}

void MtkMwx::
flushAwdlData()
{
    if (!fDmaInited || fDmaTx.desc.vaddr == NULL)
        return;
    if (fTxLock != NULL)
        IOLockLock(fTxLock);
    regWrite(MT_TX_DATA_RING_BASE + MT_DMA_CPU_IDX, fDmaTx.prod);
    if (fTxLock != NULL)
        IOLockUnlock(fTxLock);
}

bool MtkMwx::
readAwdlAnnouncementCompletions(MtkAwdl::AnnouncementCompletions &counts)
{
    counts = {};
    counts.offchan = false;
    counts.offchan2g = false;
    counts.offchanRxOpen = false;
    counts.offchanRxBa = false;
    counts.offchanNormalSwitch = false;
    counts.visitsAvailable = false;
    counts.ch149Allowed = mtkAwdlChanAllowed(fIc, 149);
    counts.ch44Allowed = mtkAwdlChanAllowed(fIc, 44);
    counts.ch6Allowed = mtkAwdlChanAllowed(fIc, 6);
    counts.dwellMs = 60;
    counts.homeMs = 250;
    counts.sent = fAwdlTxAnnOk;
    counts.failed = fAwdlTxAnnFail;
    counts.serviceSent = fAwdlTxSvcOk;
    counts.serviceFailed = fAwdlTxAnnFail;
    counts.verifiedServiceSent = fAwdlTxVerifiedSvcOk;
    counts.dataSent = fAwdlTxDataOk;
    counts.dataFailed = fAwdlTxDataFail;
    counts.dataInFlight = 0;
    counts.unicastReportedSent = fAwdlTxDataOk;
    counts.unicastReportedFailed = fAwdlTxDataFail;
    counts.txRateIdx = (uint8_t)((fAwdlRateIdx >= 0 && fAwdlRateIdx <= 10) ? fAwdlRateIdx : 2);
    counts.radioBw = mtkAwdlRadioWidth(fIc);
    counts.awayBw = 20;
    counts.peerBw = 20;
    counts.peerMaxBw = mtkAwdlMaxBw();
    counts.peerWcid = (uint16_t)(MWX_WTBL_STA - 1);
    counts.peerWcidActive = fAwdlPeerInstalled && fAwdlDevActive && fAwdlPeerChannel != 0;
    counts.peerChannel = counts.peerWcidActive ? fAwdlPeerChannel : 0;
    if (counts.peerWcidActive)
        memcpy(counts.peerMac, fAwdlPeerMac, 6);
    counts.peerBaState = MtkAwdl::PeerBaState::Disabled;
    counts.peerRxBaEnabled = false;
    counts.peerTxAmsdu = false;
    counts.peerFixedBa = false;
    counts.heEnabled = false;
    counts.bssHeReady = false;
    counts.peerHeSeen = false;
    counts.peerHeActive = false;
    {
        static bool diagValid = false;
        static uint32_t dAnnOk, dAnnFail, dSvcOk, dSvcV, dDataOk, dDataFail, dBusy, dRxAct, dRxData, dRxErr;
        static uint32_t dRxAmsdu, dRxAmsduSub;
        static int dDev;
        if (!diagValid || dAnnOk != fAwdlTxAnnOk || dAnnFail != fAwdlTxAnnFail ||
            dSvcOk != fAwdlTxSvcOk || dSvcV != fAwdlTxVerifiedSvcOk || dDataOk != fAwdlTxDataOk ||
            dDataFail != fAwdlTxDataFail || dBusy != fAwdlTxBusy ||
            dRxAct != fAwdlRxAction || dRxData != fAwdlRxData ||
            dRxErr != fAwdlRxErr || dDev != (fAwdlDevActive ? 1 : 0) ||
            dRxAmsdu != fAwdlRxAmsdu || dRxAmsduSub != fAwdlRxAmsduSub) {
            diagValid = true;
            dAnnOk = fAwdlTxAnnOk; dAnnFail = fAwdlTxAnnFail; dSvcOk = fAwdlTxSvcOk;
            dSvcV = fAwdlTxVerifiedSvcOk;
            dDataOk = fAwdlTxDataOk; dDataFail = fAwdlTxDataFail; dBusy = fAwdlTxBusy;
            dRxAct = fAwdlRxAction; dRxData = fAwdlRxData; dRxErr = fAwdlRxErr;
            dRxAmsdu = fAwdlRxAmsdu; dRxAmsduSub = fAwdlRxAmsduSub;
            dDev = fAwdlDevActive ? 1 : 0;
            char dg[224];
            snprintf(dg, sizeof(dg),
                     "dev=%d annOk=%u svcOk=%u svcV=%u annFail=%u dataOk=%u dataFail=%u busy=%u rxAct=%u rxData=%u rxErr=%u rxDrop=%u amsdu=%u sub=%u",
                     dDev, dAnnOk, dSvcOk, dSvcV, dAnnFail, dDataOk, dDataFail, dBusy,
                     dRxAct, dRxData, dRxErr, fAwdlRxDropped, dRxAmsdu, dRxAmsduSub);
            hwProp("MtkAwdlHalStats", dg);
        }
    }
    return true;
}

IOReturn MtkMwx::
setAwdlMacAddress(const uint8_t *mac, bool enable)
{
    if (enable && (!mac ||
        (!mac[0] && !mac[1] && !mac[2] && !mac[3] && !mac[4] && !mac[5]) ||
        (mac[0] & 1)))
        return kIOReturnBadArgument;
    if (!fFwLoaded || fIc == NULL || fIc->ic_state != IEEE80211_S_RUN) {
        hwProp("MtkAwdlDev", "notready");
        return kIOReturnNotReady;
    }
    if (!enable || (fAwdlDevActive && fAwdlPeerInstalled && mac &&
                    memcmp(mac, fAwdlMac, 6) != 0))
        (void)awdlPeerRemove();
    struct {
        struct {
            uint8_t omac_idx, band_idx;
            uint16_t pad;
        } __attribute__((packed)) hdr;
        struct {
            uint16_t tag, len;
            uint8_t active, pad;
            uint8_t omac_addr[6];
        } __attribute__((packed)) tlv;
    } __attribute__((packed)) dev_req;
    uint32_t st = 0;
    int rv;
    memset(&dev_req, 0, sizeof(dev_req));
    dev_req.hdr.omac_idx = 1; /* HW_BSSID_1 */
    dev_req.hdr.band_idx = 0;
    dev_req.tlv.tag = htole16(DEV_INFO_ACTIVE);
    dev_req.tlv.len = htole16((uint16_t)sizeof(dev_req.tlv));
    dev_req.tlv.active = enable ? 1 : 0;
    if (mac)
        memcpy(dev_req.tlv.omac_addr, mac, 6);
    rv = mcuSendWaitStatus(MCU_UNI_CMD_DEV_INFO_UPDATE, &dev_req, sizeof(dev_req), &st);
    if (rv == 0 && st == 0) {
        fAwdlDevActive = enable;
        if (enable && mac) {
            memcpy(fAwdlMac, mac, 6);
            /* Ensure A2/A3/mcast-filtered/mcast/bcast/other-BSS drops are
             * open for OMAC1 AWDL RX (issue #65 HomeOnly group RX). */
            const uint32_t awdlRxBits = 0x00000020U | 0x00000040U | 0x00000080U |
                0x00000100U | 0x00000200U | 0x00000400U | 0x00020000U;
            regRmw(MT_WF_RFCR(0), 0, awdlRxBits);
            regRmw(MT_WF_RFCR(1), 0, awdlRxBits);
        } else
            memset(fAwdlMac, 0, sizeof(fAwdlMac));
    }
    char dg[112];
    snprintf(dg, sizeof(dg), "%s mac=%02x:%02x:%02x:%02x:%02x:%02x rv=%d st=0x%x active=%d",
             enable ? "on" : "off",
             mac ? mac[0] : 0, mac ? mac[1] : 0, mac ? mac[2] : 0,
             mac ? mac[3] : 0, mac ? mac[4] : 0, mac ? mac[5] : 0,
             rv, (unsigned)st, fAwdlDevActive ? 1 : 0);
    hwProp("MtkAwdlDev", dg);
    return (rv == 0 && st == 0) ? kIOReturnSuccess : kIOReturnIOError;
}

bool MtkMwx::
awdlRxEnqueue(mbuf_t packet, uint8_t chan, int32_t rssi, uint8_t action)
{
    if (packet == NULL)
        return false;
    if (fAwdlRxLock == NULL) {
        mbuf_freem(packet);
        fAwdlRxErr++;
        return false;
    }
    IOLockLock(fAwdlRxLock);
    const uint32_t qcount = (fAwdlRxqTail + kAwdlRxQueueSize - fAwdlRxqHead) % kAwdlRxQueueSize;
    if (qcount >= kAwdlRxQueueSize - 1) {
        IOLockUnlock(fAwdlRxLock);
        fAwdlRxDropped++;
        mbuf_freem(packet);
        return false;
    }
    AwdlRxItem &item = fAwdlRxQueue[fAwdlRxqTail];
    item.packet = packet;
    item.chan = chan;
    item.rssi = rssi;
    item.action = action;
    fAwdlRxqTail = (fAwdlRxqTail + 1) % kAwdlRxQueueSize;
    IOLockUnlock(fAwdlRxLock);
    return true;
}

bool MtkMwx::
rxAwdlDispatch(const uint8_t *fr, uint32_t flen, uint8_t chan, int32_t rssi_dbm)
{
    static const uint8_t awdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
    static const uint8_t actionSig[5] = {127, 0x00, 0x17, 0xf2, 8};
    IOEthernetController *ctrl;
    mbuf_t m;
    bool isAction, isData;

    if (!mtk_awdl_diagnostics_enabled() || fr == NULL || flen < 24)
        return false;
    const uint8_t fc0 = fr[0], fc1 = fr[1];
    const uint8_t type = fc0 & IEEE80211_FC0_TYPE_MASK;
    const uint8_t subtype = fc0 & IEEE80211_FC0_SUBTYPE_MASK;
    isAction = (type == IEEE80211_FC0_TYPE_MGT && subtype == IEEE80211_FC0_SUBTYPE_ACTION &&
                flen >= 24 + sizeof(actionSig) &&
                memcmp(fr + 24, actionSig, sizeof(actionSig)) == 0);
    isData = ((fc0 == 0x08 || fc0 == 0x88) && !(fc1 & 3) && flen >= 24 &&
              memcmp(fr + 16, awdlBssid, sizeof(awdlBssid)) == 0);
    if (!isAction && !isData)
        return false;
    ctrl = getController();
    if (ctrl == NULL) {
        fAwdlRxErr++;
        return true;
    }
    if (rssi_dbm >= 0 || rssi_dbm <= -128) {
        if (fRxDataRssi < 0 && fRxDataRssi > -128)
            rssi_dbm = fRxDataRssi;
        else
            rssi_dbm = -60;
    }
    /* AWDL A-MSDU in a QoS Data MPDU (fc0=0x88, QoS A-MSDU present bit):
     * deaggregate into plain 24-byte 802.11 Data frames with subframe
     * DA/SA and the original AWDL BSSID/sequence, matching what the host
     * MtkAWDLInterface::observeData() parser expects (A-MSDU bit rejected). */
    if (isData && fc0 == 0x88 && flen >= 26 && (fr[24] & 0x80)) {
        const uint32_t hdr = 26U + ((fc1 & IEEE80211_FC1_ORDER) ? 4U : 0U);
        uint32_t off = hdr;
        int subframes = 0;
        fAwdlRxAmsdu++;
        while (off + 14 <= flen) {
            const uint8_t *sub = fr + off;
            const uint32_t slen = ((uint32_t)sub[12] << 8) | (uint32_t)sub[13];
            if (slen < 16 || off + 14 + slen > flen) {
                fAwdlRxErr++;
                break;
            }
            const uint32_t outlen = 24 + slen;
            m = ctrl->allocatePacket((UInt32)outlen);
            if (m == NULL) {
                fAwdlRxErr++;
                break;
            }
            if (mbuf_data(m) != NULL && mbuf_len(m) >= outlen) {
                uint8_t *dst = (uint8_t *)mbuf_data(m);
                memcpy(dst, fr, 24);
                dst[0] = 0x08;
                dst[1] = fr[1] & (uint8_t)~(0x80U | 0x47U);
                memcpy(dst + 4, sub, 6);        /* addr1 = subframe DA */
                memcpy(dst + 10, sub + 6, 6);   /* addr2 = subframe SA */
                memcpy(dst + 16, fr + 16, 6);   /* addr3 = AWDL BSSID (unchanged) */
                memcpy(dst + 22, fr + 22, 2);   /* sequence number from MPDU */
                dst[22] &= 0xf0;                /* fragment number = 0 */
                memcpy(dst + 24, sub + 14, slen);
                mbuf_setdata(m, dst, outlen);
                mbuf_pkthdr_setlen(m, outlen);
                mbuf_setlen(m, outlen);
            } else {
                uint8_t hdrbuf[24];
                memcpy(hdrbuf, fr, 24);
                hdrbuf[0] = 0x08;
                hdrbuf[1] = fr[1] & (uint8_t)~(0x80U | 0x47U);
                memcpy(hdrbuf + 4, sub, 6);
                memcpy(hdrbuf + 10, sub + 6, 6);
                memcpy(hdrbuf + 16, fr + 16, 6);
                memcpy(hdrbuf + 22, fr + 22, 2);
                hdrbuf[22] &= 0xf0;
                if (mbuf_copyback(m, 0, sizeof(hdrbuf), hdrbuf, MBUF_WAITOK) != 0 ||
                    mbuf_copyback(m, sizeof(hdrbuf), slen, sub + 14, MBUF_WAITOK) != 0) {
                    mbuf_freem(m);
                    fAwdlRxErr++;
                    break;
                }
                mbuf_pkthdr_setlen(m, outlen);
            }
            const bool queued = awdlRxEnqueue(m, chan, rssi_dbm, 0);
            subframes++;
            uint32_t adv = (14U + slen + 3U) & ~3U;
            if (adv < 14U)
                break;
            off += adv;
            if (queued)
                mtkAwdlRxKick(ctrl);
        }
        fAwdlRxAmsduSub += (uint32_t)subframes;
        if (subframes == 0)
            fAwdlRxErr++;
        return true;
    }

    m = ctrl->allocatePacket((UInt32)flen);
    if (m == NULL) {
        fAwdlRxErr++;
        return true;
    }
    if (mbuf_data(m) != NULL && mbuf_len(m) >= flen) {
        memcpy(mbuf_data(m), fr, flen);
        mbuf_setdata(m, mbuf_data(m), flen);
        mbuf_pkthdr_setlen(m, flen);
        mbuf_setlen(m, flen);
    } else {
        if (mbuf_copyback(m, 0, (size_t)flen, fr, MBUF_WAITOK) != 0) {
            mbuf_freem(m);
            fAwdlRxErr++;
            return true;
        }
        mbuf_pkthdr_setlen(m, flen);
    }
    if (awdlRxEnqueue(m, chan, rssi_dbm, isAction ? 1 : 0))
        mtkAwdlRxKick(ctrl);
    return true;
}

/* Called on the AWDL/WCL workloop (gMtkWorkloop) by the controller timer:
 * deliver queued AWDL RX frames to MtkAWDLInterface inside the gate. */
int MtkMwx::
serviceAwdlRx()
{
    IOEthernetController *ctrl = getController();
    if (ctrl == NULL || fAwdlRxLock == NULL)
        return 0;
    if (fAwdlPeerRemoveReq) {
        fAwdlPeerRemoveReq = 0;
        (void)awdlPeerRemove();
    }
    int processed = 0;
    for (;;) {
        AwdlRxItem item;
        IOLockLock(fAwdlRxLock);
        if (fAwdlRxqHead == fAwdlRxqTail) {
            IOLockUnlock(fAwdlRxLock);
            break;
        }
        item = fAwdlRxQueue[fAwdlRxqHead];
        fAwdlRxQueue[fAwdlRxqHead].packet = NULL;
        fAwdlRxqHead = (fAwdlRxqHead + 1) % kAwdlRxQueueSize;
        IOLockUnlock(fAwdlRxLock);
        if (item.packet == NULL)
            continue;
        if (item.action) {
            fAwdlRxAction++;
            mtkAwdlObserveAction(ctrl, item.packet, item.chan, item.rssi);
        } else {
            fAwdlRxData++;
            mtkAwdlObserveData(ctrl, item.packet, item.chan, false, 0);
        }
        mbuf_freem(item.packet);
        processed++;
        if (processed >= 64)
            break;
    }
    return processed;
}
#endif

int MtkMwx::
getTxNSS()
{
    return 2;
}

UInt32 MtkMwx::
supportedFeatures()
{
    return kIONetworkFeatureMultiPages;
}

uint32_t MtkMwx::
getTxQueueSize()
{
    return 256;
}

// ---- MtkDriverController ----

void MtkMwx::
clearScanningFlags()
{
}

IOReturn MtkMwx::
setMulticastList(IOEthernetAddress *addr, int count)
{
    return kIOReturnSuccess;
}

/* ========================================================================
 * P2 B7b: MCU command channel + firmware download
 * Ported from OpenBSD sys/dev/pci/if_mwx.c:
 *   mwx_mcu_send_mbuf()/mwx_mcu_patch_sem_ctrl()/mwx_mcu_init_download()/
 *   mwx_mcu_send_firmware()/mwx_mcu_start_patch()/mwx_mcu_start_firmware()/
 *   mwx_get_data_mode()/mwx_mcu_gen_dl_mode()/mwx_load_firmware().
 * Firmware images come from include/FwBinary.cpp (zlib) via FwData.h.
 * ======================================================================== */

struct mtk_mcu_txd {
    uint32_t txd[8];
    uint16_t len;
    uint16_t pq_id;
    uint8_t cid, pkt_type, set_query, seq, uc_d2b0_rev, ext_cid, s2d_index, ext_cid_ack;
    uint32_t reserved[5];
} __attribute__((packed, aligned(4)));

struct mtk_mcu_rxd {
    uint16_t len;
    uint16_t pkt_type_id;
    uint8_t eid, seq, option, pad0, ext_eid, pad1[2], s2d_index;
} __attribute__((packed));

struct mtk_patch_hdr {
    char build_date[16];
    char platform[4];
    uint32_t hw_sw_ver;
    uint32_t patch_ver;
    uint16_t checksum;
    uint16_t reserved;
    struct {
        uint32_t patch_ver, subsys, feature, n_region, crc, reserved[11];
    } desc;
} __attribute__((packed));

struct mtk_patch_sec {
    uint32_t type, offs, size;
    union {
        uint32_t spec[13];
        struct { uint32_t addr, len, sec_key_idx, align_len, reserved[9]; } info;
    };
} __attribute__((packed));

struct mtk_fw_trailer {
    uint8_t chip_id, eco_code, n_region, format_ver, format_flag, reserved[2];
    char fw_ver[10];
    char build_date[15];
    uint32_t crc;
} __attribute__((packed));

struct mtk_fw_region {
    uint32_t decomp_crc, decomp_len, decomp_blk_sz;
    uint8_t reserved[4];
    uint32_t addr, len;
    uint8_t feature_set, reserved1[15];
} __attribute__((packed));

static inline uint32_t mtk_be32(const void *p) { uint32_t v; memcpy(&v, p, 4); return be32toh(v); }
static inline uint32_t mtk_le32(const void *p) { uint32_t v; memcpy(&v, p, 4); return le32toh(v); }

void MtkMwx::
txRingReclaim(MwxDmaQueue *q)
{
    struct mtk_mwx_desc *d = (struct mtk_mwx_desc *)q->desc.vaddr;
    uint32_t last;

    if (d == NULL || q->count == 0)
        return;
    last = regRead(q->regbase + MT_DMA_DMA_IDX) % q->count;
    while (q->cons != last) {
        d[q->cons].buf0 = 0;
        d[q->cons].buf1 = 0;
        d[q->cons].info = 0;
        d[q->cons].ctrl = htole32(MT_DMA_CTL_DMA_DONE);
        q->cons = (q->cons + 1) % q->count;
    }
}

/* P5 async TX: reclaim completed TX data descriptors. Buffers live in
 * fTxSlots[slot] and are kept allocated for reuse by subsequent frames
 * that wrap around to the same ring slot. */
void MtkMwx::
txDataReclaim()
{
    struct mtk_mwx_desc *d;
    uint32_t raw, last;

    if (!fDmaInited || fDmaTx.desc.vaddr == NULL || fDmaTx.count == 0)
        return;
    raw = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DMA_IDX);
    if (raw == 0xffffffffU)
        return;
    last = raw % fDmaTx.count;
    d = (struct mtk_mwx_desc *)fDmaTx.desc.vaddr;
    while (fDmaTx.cons != last) {
        uint32_t c = fDmaTx.cons;
        d[c].buf0 = 0;
        d[c].buf1 = 0;
        d[c].info = 0;
        d[c].ctrl = htole32(MT_DMA_CTL_DMA_DONE);
        fDmaTx.cons = (c + 1) % fDmaTx.count;
    }
    __sync_synchronize();
}

/* Put one DMA buffer (hdr || data) on a TX ring, bump CPU_IDX, wait for the
 * hardware consumer index to catch up, then free the buffer. */
bool MtkMwx::
txRingSend(MwxDmaQueue *q, const void *hdr, size_t hdrlen, const void *data, size_t len)
{
    MwxDmaBuf b;
    struct mtk_mwx_desc *d;
    size_t tot = hdrlen + len;
    uint32_t idx;
    int t;

    if (q->desc.vaddr == NULL || tot == 0 || tot > 0x3fff)
        return false;
    memset(&b, 0, sizeof(b));
    if (!dmaAlloc(&b, (tot + 15) & ~(size_t)15, 0x10))
        return false;
    if (hdrlen)
        memcpy(b.vaddr, hdr, hdrlen);
    if (len)
        memcpy((uint8_t *)b.vaddr + hdrlen, data, len);
    __sync_synchronize();

    d = (struct mtk_mwx_desc *)q->desc.vaddr;
    idx = q->prod;
    d[idx].buf0 = (uint32_t)b.paddr;
    d[idx].buf1 = 0;
    d[idx].info = 0;
    d[idx].ctrl = htole32(MT_DMA_CTL_SD_LEN0((uint32_t)tot) | MT_DMA_CTL_LAST_SEC0);
    __sync_synchronize();
    q->prod = (idx + 1) % q->count;
    regWrite(q->regbase + MT_DMA_CPU_IDX, q->prod);

    for (t = 0; t < 1000; t++) {
        if (regRead(q->regbase + MT_DMA_DMA_IDX) % q->count == q->prod)
            break;
        IODelay(200);
    }
    if (t >= 1000) {
        /* Timeout: WFDMA/MCU may still own this descriptor; keep the DMA
         * buffer alive (freed in hwTeardown) so a late fetch cannot read
         * freed memory. */
        if (fTxOrphanN < sizeof(fTxOrphan) / sizeof(fTxOrphan[0]))
            fTxOrphan[fTxOrphanN++] = b;
        return false;
    }
    txRingReclaim(q);
    dmaFree(&b);
    return true;
}

/*
 * P3 RX: parse a received 802.11 frame from a NORMAL / NORMAL_MCU packet.
 * Layout (Linux mt7921_mac_fill_rx):
 *   [24B HW rxd: rxd0..rxd5] [optional groups per rxd1 bits 14/11/12/13/15]
 *   [802.11 frame]
 * Group sizes: GROUP_4=16B, GROUP_1=16B, GROUP_2=8B, GROUP_3(P-RXV)=8B,
 * GROUP_5 (inside group3) = 24B + 48B; plus 2 * HDR_OFFSET(rxd2[15:14]) pad.
 */
/* P5 diagnostics: decode PKT_TYPE_TXS (0) records (8 dwords each, after the
 * 2-dword packet header) from Linux mt7921_mac_add_txs / mt76_connac2_mac.h. */
void MtkMwx::
mtkParseTxs(const uint8_t *buf, uint32_t plen)
{
    uint32_t off = 8;

    while (off + 32 <= plen) {
        uint32_t w[8];
        int i;
        for (i = 0; i < 8; i++) {
            const uint8_t *p = buf + off + i * 4;
            w[i] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
        if (((w[0] >> 23) & 3) > 1) {
            off += 32;
            continue;
        }
        fTxsCount++;
        fTxsFixed = (w[0] >> 31) & 1;
        fTxsBw = (w[0] >> 29) & 3;
        fTxsRate = w[0] & 0x3fff;
        if (w[0] & (1U << 16)) fTxsAckTo++;
        if (w[0] & (1U << 17)) fTxsRtsTo++;
        if (w[0] & (1U << 18)) fTxsQTo++;
        if (w[0] & (1U << 22)) fTxsBaErr++;
        if (w[0] & ((7U << 16) | (1U << 20) | (1U << 22)))
            fTxsErr++;
        fTxsWcid = (w[2] >> 16) & 0x3ff;
        fTxsPid = (w[3] >> 24) & 0xff;
        fTxsTxCnt = (w[5] >> 23) & 0x1ff;
        fTxsFailCnt = (w[6] >> 23) & 0x1ff;
        fTxsRetryCnt = (w[7] >> 23) & 0x1ff;
        fTxsPwr = w[1] & 0xff;     /* MT_TXS1_TX_POWER_DBM */
        fTxsSumTx += fTxsTxCnt;
        fTxsSumRetry += fTxsRetryCnt;
        if (fTxsWcid == MWX_WTBL_RESERVED && fTxsPid == 0x7d) {
            char dg[224];
            snprintf(dg, sizeof(dg),
                     "wcid=%u pid=0x%02x rate=0x%x fixed=%u bw=%u pwr=%u tx=%u fail=%u retry=%u w0=%08x w2=%08x w4=%08x w6=%08x",
                     (unsigned)fTxsWcid, (unsigned)fTxsPid, (unsigned)fTxsRate,
                     (unsigned)fTxsFixed, (unsigned)fTxsBw, (unsigned)fTxsPwr,
                     (unsigned)fTxsTxCnt, (unsigned)fTxsFailCnt, (unsigned)fTxsRetryCnt,
                     w[0], w[2], w[4], w[6]);
            hwProp("MtkAwdlTxs", dg);
        }
        {
            uint64_t bnow = mach_absolute_time();
            uint32_t bi;
            for (bi = 0; bi < MTK_BURST_N; bi++) {
                MtkBurstEntry *be = &gMtkBurst[bi];
                if (be->valid && !be->done &&
                    be->pid == (uint16_t)(fTxsPid & 0xff)) {
                    be->txs_hw = w[4];
                    be->parse_us = (uint32_t)(bnow / 1000ULL);
                    be->txdel = (uint16_t)(w[2] & 0xffff);
                    be->done = 1;
                    break;
                }
            }
        }
        if (gMtkIcmp.pending && gMtkIcmp.req_tick != 0 &&
            fPingTxPid != 0 &&
            (uint8_t)fTxsPid == (uint8_t)fPingTxPid) {
            uint64_t tnow = mach_absolute_time();
            uint64_t tlat = tnow >= gMtkIcmp.req_tick ?
                            tnow - gMtkIcmp.req_tick : 0;
            gMtkIcmp.txs_tick = tnow;
            gMtkIcmp.txs_poll_gap_us = (uint32_t)(fPollGapLast / 1000ULL);
            gMtkIcmp.txs_hw_ts = w[4];
            gMtkIcmp.hw_have_txs = 1;
            gMtkIcmp.txs_ps_flag = (w[0] >> 21) & 1;
            gMtkIcmp.txs_txdelay_us = w[2] & 0xffff;
            gMtkIcmp.txs_raw0 = w[0];
            gMtkIcmp.last_txs_lat = tlat;
            if (tlat > gMtkIcmp.max_txs_lat)
                gMtkIcmp.max_txs_lat = tlat;
            gMtkIcmp.txs_count++;
        }
        off += 32;
    }
}

/* PKT_TYPE_TXRX_NOTIFY (6): mt76_connac_tx_free header + info words. */
void MtkMwx::
mtkParseTxFree(const uint8_t *buf, uint32_t plen)
{
    uint32_t count, i, off = 8;

    if (plen < 8)
        return;
    fTxFreePkts++;
    count = ((uint32_t)buf[2] | ((uint32_t)buf[3] << 8)) & 0x3ff;
    /* Linux mt7921_mac_tx_free: a PAIR entry is followed by an extra MSDU
     * entry; it increments the loop bound by one. */
    for (i = 0; i < count && off + 4 <= plen; i++, off += 4) {
        uint32_t info = (uint32_t)buf[off] | ((uint32_t)buf[off + 1] << 8) |
                        ((uint32_t)buf[off + 2] << 16) | ((uint32_t)buf[off + 3] << 24);
        if (info & (1U << 31)) {
            count++;
            continue;   /* new wcid pair marker */
        }
        fTxFreeMsdu++;
        {
            bool dropped = ((info >> 13) & 3) != 0;
            uint32_t rc = info & 0xfff;
            if (dropped)
                fTxFreeDrop++;
            if (rc > 1)
                fTxFreeRetry += rc - 1;
            if (dropped) {
                fTxRateBad += 3;
            } else if (rc > 10) {
                fTxRateBad += 1;
            } else if (rc <= 1) {
                if (fTxRateGood < 100000)
                    fTxRateGood++;
            }
            if (fTxRateBad >= 6) {
                fTxRateBad = 0;
                fTxRateGood = 0;
                if (fTxRateLevel < 5)
                    fTxRateLevel++;
            } else if (fTxRateGood >= 500 && !dropped) {
                fTxRateGood = 0;
                if (fTxRateLevel > 0)
                    fTxRateLevel--;
            }
        }
        {
            uint32_t msdu = (info >> 16) & 0x7fff;
            uint32_t pid = msdu & 0x7f;
            if (fTxSubmitTick[pid] != 0) {
                uint64_t now = mach_absolute_time();
                uint64_t dt = now > fTxSubmitTick[pid] ?
                              now - fTxSubmitTick[pid] : 0;
                fTxSubmitTick[pid] = 0;
                if (gMtkIcmp.pending && pid == (uint32_t)fPingTxPid)
                    gMtkIcmp.txdone_tick = now;
                {
                    uint32_t bi;
                    for (bi = 0; bi < MTK_BURST_N; bi++) {
                        MtkBurstEntry *be = &gMtkBurst[bi];
                        if (be->valid && !be->freed &&
                            be->pid == (uint16_t)pid) {
                            be->free_us = (uint32_t)(now / 1000ULL);
                            be->free_rc = (uint16_t)(info & 0xfff);
                            be->freed = 1;
                            break;
                        }
                    }
                }
                fTxLatCount++;
                fTxLatSum += dt;
                if (dt > fTxLatMax)
                    fTxLatMax = dt;
                {
                    uint32_t dus = (uint32_t)(dt / 1000ULL);
                    if (dus < 1000U)
                        fTxLatB[0]++;
                    else if (dus < 5000U)
                        fTxLatB[1]++;
                    else if (dus < 20000U)
                        fTxLatB[2]++;
                    else if (dus < 100000U)
                        fTxLatB[3]++;
                    else if (dus < 500000U)
                        fTxLatB[4]++;
                    else
                        fTxLatB[5]++;
                }
            }
        }
    }
}

void MtkMwx::
rxParseFrame(const uint8_t *buf, uint32_t plen, uint32_t ring, struct mbuf_list *batch)
{
    uint32_t rxd[6], rxd1, rxd2, rxd3, off, flen;
    int i;

    (void)ring;
    if (buf == NULL || plen < 24)
        return;
    for (i = 0; i < 6; i++)
        rxd[i] = (uint32_t)buf[4 * i] | ((uint32_t)buf[4 * i + 1] << 8) |
                 ((uint32_t)buf[4 * i + 2] << 16) | ((uint32_t)buf[4 * i + 3] << 24);
    rxd1 = rxd[1];
    rxd2 = rxd[2];
    rxd3 = rxd[3];
    if (rxd1 & (MT_RXD1_NORMAL_ICV_ERR | MT_RXD1_NORMAL_TKIP_MIC_ERR |
                MT_RXD1_NORMAL_FCS_ERR)) {
        fRxErrors++;
        return;
    }
    uint32_t hw_ts = 0;
    int hw_ts_ok = 0;

    off = 24;
    if (rxd1 & (1U << 14))      /* GROUP_4 */
        off += 16;
    if (rxd1 & (1U << 11))      /* GROUP_1 */
        off += 16;
    if (rxd1 & (1U << 12)) {    /* GROUP_2: MACTIME timestamp (us) in first dword */
        if (off + 4 <= plen) {
            hw_ts = (uint32_t)buf[off] | ((uint32_t)buf[off + 1] << 8) |
                    ((uint32_t)buf[off + 2] << 16) |
                    ((uint32_t)buf[off + 3] << 24);
            hw_ts_ok = 1;
        }
        off += 8;
    }
    if (rxd1 & (1U << 13)) {    /* GROUP_3 (P-RXV) */
        off += 8;
        if (rxd1 & (1U << 15))  /* GROUP_5 */
            off += 24 + 48;
    }
    off += 2 * ((rxd2 >> 14) & 0x3);   /* HDR_OFFSET pad */
    if (off + 10 > plen)
        return;
    flen = plen - off;
    if (fHwDbg && fHwCrypto) {
        /* MTHW diagnostics: snapshot any frame descriptor (works even when
         * hardware RX header translation delivers non-802.11 payloads). */
        fRxAnyDbgN++;
        fRxAnyDbgOff = off;
        fRxAnyDbgLen = flen;
        for (i = 0; i < 6; i++)
            fRxAnyDbgRxd[i] = rxd[i];
        fRxAnyDbgRawN = flen < sizeof(fRxAnyDbgFr) ? flen :
                        (uint32_t)sizeof(fRxAnyDbgFr);
        memcpy(fRxAnyDbgFr, buf + off, flen < 48 ? flen : 48);
        if (rxd2 & (1U << 13)) {
            /* MT_RXD2_NORMAL_HDR_TRANS: payload is no longer an 802.11
             * frame (MT7922 delivered translated header); drop after the
             * diagnostic snapshot instead of injecting garbage. */
            return;
        }
    }
    if ((rxd[4] & 0x3) != 0 && flen >= sizeof(struct ieee80211_frame)) {
        /* Hardware A-MSDU payload format (rxd4 PAYLOAD_FORMAT != 0): two
         * extra bytes sit between the 802.11 header and the CCMP header /
         * payload.  Linux mt7921_mac_fill_rx removes them (memmove header
         * +2 then skb_pull(2)); remove the same 2 bytes in place here,
         * otherwise CCMP get_pn sees a bad ExtIV and decryption fails. */
        struct ieee80211_frame *wh = (struct ieee80211_frame *)(uintptr_t)(buf + off);
        uint32_t hl = ieee80211_get_hdrlen(wh);
        if (hl + 2 <= flen) {
            memmove((uint8_t *)wh + hl, (const uint8_t *)wh + hl + 2,
                    flen - hl - 2);
            flen -= 2;
        }
    }
    fRxFrames++;
    {
        const uint8_t *fr = buf + off;
        uint8_t fc0 = fr[0];
        uint8_t type = fc0 & IEEE80211_FC0_TYPE_MASK;
        uint8_t subtype = fc0 & IEEE80211_FC0_SUBTYPE_MASK;
        /* RX address/BSSID pre-filter (STA mode).
         * The RFCR drop bits are kept relaxed so unicast to the current
         * (private) MAC reaches the host even when the firmware OMAC filter
         * is stale.  That also lets through (a) unicast to other MACs (e.g.
         * a stale DEAUTH for the factory MAC, which net80211 accepted and
         * tore down the private-MAC link with IEEE reason 34) and (b) data
         * from other BSSes on the same 80MHz channel; feeding those to
         * net80211 poisoned the TID0 RX BlockAck reorder window
         * (wrongbss=40k, below=87k, lost=8k) and crushed TCP throughput.
         * Drop them here before any mbuf/net80211 work. */
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
        if (mtk_awdl_diagnostics_enabled() && flen >= 24) {
            int32_t earlyRssi = (fRxDataRssi < 0 && fRxDataRssi > -128) ? fRxDataRssi : -60;
            uint8_t earlyChan = (uint8_t)((rxd3 >> 8) & 0xff);
            if (earlyChan == 0)
                earlyChan = (fCurChan > 0 && fCurChan <= IEEE80211_CHAN_MAX) ? (uint8_t)fCurChan : 0;
            if (rxAwdlDispatch(fr, flen, earlyChan, earlyRssi))
                return;
        }
#endif
        if (fIc != NULL && type != IEEE80211_FC0_TYPE_CTL && flen >= 24) {
            const uint8_t *a1 = fr + 4;
            const uint8_t *a2 = fr + 10;
            const uint8_t *my = fIc->ic_myaddr;
            bool myValid = (my[0] | my[1] | my[2] | my[3] |
                            my[4] | my[5]) != 0;
            bool a1multi = IEEE80211_IS_MULTICAST(a1) != 0;
            bool a1me = IEEE80211_ADDR_EQ(a1, my);
            if (myValid && !a1multi && !a1me) {
                fRxDropNotMe++;
                return;
            }
            if (type == IEEE80211_FC0_TYPE_DATA &&
                fIc->ic_state >= IEEE80211_S_AUTH) {
                const uint8_t *bssid = NULL;
                if (fIc->ic_bss != NULL) {
                    const uint8_t *nb = fIc->ic_bss->ni_bssid;
                    if ((nb[0] | nb[1] | nb[2] | nb[3] |
                         nb[4] | nb[5]) != 0)
                        bssid = nb;
                }
                if (bssid == NULL && (fIc->ic_flags & IEEE80211_F_DESBSSID)) {
                    const uint8_t *db = fIc->ic_des_bssid;
                    if ((db[0] | db[1] | db[2] | db[3] |
                         db[4] | db[5]) != 0)
                        bssid = db;
                }
                if (bssid != NULL && !IEEE80211_ADDR_EQ(a2, bssid)) {
                    fRxDropOtherBss++;
                    return;
                }
            }
        }
        if (type == IEEE80211_FC0_TYPE_MGT &&
            subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP) {
            uint32_t n = flen < sizeof(fRxAssocSnap) ? flen : (uint32_t)sizeof(fRxAssocSnap);
            fRxAssocSnapLen = flen;
            memset(fRxAssocSnap, 0, sizeof(fRxAssocSnap));
            memcpy(fRxAssocSnap, fr, n);
        }
        uint8_t chan = (uint8_t)((rxd3 >> 8) & 0xff);
        bool hwdec = ((rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) != 0) &&
                     !(rxd1 & (MT_RXD1_NORMAL_CM | MT_RXD1_NORMAL_CLM));
        if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN) {
            if (type == IEEE80211_FC0_TYPE_DATA) {
                fRunDataRx++;
                if (!fRunSnapValid) {
                    uint32_t rn = flen < sizeof(fRunSnap) ? flen : (uint32_t)sizeof(fRunSnap);
                    fRunSnapValid = 1;
                    fRunSnapFc[0] = fr[0];
                    fRunSnapFc[1] = fr[1];
                    fRunSnapLen = flen;
                    memcpy(fRunSnap, fr, rn);
                }
                if (hwdec) fRunProtRx++;
            } else if (type == IEEE80211_FC0_TYPE_MGT) {
                if (subtype == IEEE80211_FC0_SUBTYPE_BEACON)
                    fRunBeaconRx++;
                else
                    fRunMgmtOther++;
            } else if (type == IEEE80211_FC0_TYPE_CTL) {
                fRunCtlRx++;
            }
        }
        if ((fHwDbg || fRxProtDbgAll) && type == IEEE80211_FC0_TYPE_DATA &&
            (fr[1] & IEEE80211_FC1_PROTECTED)) {
            /* MTHW diagnostics: snapshot last protected DATA frame while the
             * hardware-crypto experiment is active (no cost in SW path). */
            fRxProtDbgN++;
            fRxProtDbgOff = off;
            fRxProtDbgLen = flen;
            for (i = 0; i < 6; i++)
                fRxProtDbgRxd[i] = rxd[i];
            fRxProtDbgRawN = plen < sizeof(fRxProtDbgRaw) ? plen :
                             (uint32_t)sizeof(fRxProtDbgRaw);
            memcpy(fRxProtDbgRaw, buf, fRxProtDbgRawN);
            fRxProtDbgFrN = flen < sizeof(fRxProtDbgFr) ? flen :
                            (uint32_t)sizeof(fRxProtDbgFr);
            memcpy(fRxProtDbgFr, fr, fRxProtDbgFrN);
        }
        int32_t rssi_dbm = 0;

        if (rxd1 & (1U << 13)) {    /* P-RXV: rate (v0) + RCPI per chain (v1) */
            uint32_t rxvoff = 24;
            uint32_t v0 = 0, v1 = 0;
            int8_t chain[4], signal = -128;
            int nss, si;

            if (rxd1 & (1U << 14))
                rxvoff += 16;
            if (rxd1 & (1U << 11))
                rxvoff += 16;
            if (rxd1 & (1U << 12))
                rxvoff += 8;
            if (rxvoff + 4 <= plen)
                v0 = (uint32_t)buf[rxvoff] | ((uint32_t)buf[rxvoff + 1] << 8) |
                     ((uint32_t)buf[rxvoff + 2] << 16) | ((uint32_t)buf[rxvoff + 3] << 24);
            if (rxd1 & (1U << 15)) {
                /* GROUP_5: after P-RXV (8B) skip 6 dwords (24B), new rxv[0] = RCPI.
                 * Linux: rxv = start; rxd += 2; if G5 { rxd += 6; rxv=rxd; v1=rxv[0]; rxd+=12; } */
                uint32_t o5 = rxvoff + 8 + 24;
                if (o5 + 4 <= plen)
                    v1 = (uint32_t)buf[o5] | ((uint32_t)buf[o5 + 1] << 8) |
                         ((uint32_t)buf[o5 + 2] << 16) | ((uint32_t)buf[o5 + 3] << 24);
            } else if (rxvoff + 8 <= plen) {
                v1 = (uint32_t)buf[rxvoff + 4] | ((uint32_t)buf[rxvoff + 5] << 8) |
                     ((uint32_t)buf[rxvoff + 6] << 16) | ((uint32_t)buf[rxvoff + 7] << 24);
            }
            fRxRateV0 = v0;
            fRxRateV1 = v1;
            fRxRateMode = (v0 >> 24) & 0xf;
            fRxRateIdx = v0 & 0x7f;
            fRxRateNsts = ((v0 >> 7) & 0x7) + 1;
            for (si = 0; si < 4; si++)
                chain[si] = (int8_t)(((int)((v1 >> (si * 8)) & 0xff) - 220) / 2);
            nss = fNicNss;
            if (nss < 1 || nss > 4)
                nss = 1;
            for (si = 0; si < nss; si++) {
                if (chain[si] < 0 && chain[si] > signal)
                    signal = chain[si];
            }
            rssi_dbm = signal;
            if (rssi_dbm < 0 && rssi_dbm > -100) {
                if (fTxRssiAvg <= -100 || fTxRssiAvg == 0)
                    fTxRssiAvg = rssi_dbm;
                else
                    fTxRssiAvg = (fTxRssiAvg * 3 + rssi_dbm) / 4;
            }
        }
        /* P8: learn the 802.11d Country IE from management frames.
         * Scan-time beacons/probe responses establish an initial country
         * when unknown; once associated, only frames from our BSS (assoc
         * response, or beacons/probe responses with addr2 == BSSID) may
         * change it. */
        if (type == IEEE80211_FC0_TYPE_MGT && fIc != NULL) {
            uint32_t ieoff = 0;
            int prio = 0;
            if (subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP && flen >= 30) {
                ieoff = 30;
                prio = 2;
            } else if ((subtype == IEEE80211_FC0_SUBTYPE_BEACON ||
                        subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP) &&
                       flen >= 36) {
                ieoff = 36;
                if (fIc->ic_state == IEEE80211_S_RUN &&
                    fIc->ic_bss != NULL &&
                    memcmp(fr + 10, fIc->ic_bss->ni_bssid, 6) == 0)
                    prio = 3;
                else if (fIc->ic_state != IEEE80211_S_RUN)
                    prio = 1;
            }
            if (ieoff != 0) {
                char cc[3];
                if (mtk_ie_parse_country(fr, flen, ieoff, cc)) {
                    bool accept = (prio >= 2) ||
                                  (prio == 1 && fCountryIE[0] == 0);
                    fCountryIeHits++;
                    if (accept && (fCountryIE[0] != cc[0] ||
                                   fCountryIE[1] != cc[1])) {
                        fCountryIE[0] = cc[0];
                        fCountryIE[1] = cc[1];
                        fCountryIE[2] = '\0';
                        fCountrySrc = (uint32_t)prio;
                        fCountryUpdates++;
                        fCountryUpdated = 1;
                        if (fHwType == MWX_HW_MT7925)
                            fMt7925CountryPending = true;
                    }
                }
            }
        }
        if (type == IEEE80211_FC0_TYPE_CTL) {
            fRxCtrlN++;
            if (subtype == IEEE80211_FC0_SUBTYPE_BAR) {
                fRxCtrlBar++;
                if (fRxCtrlBarRawLen == 0 && flen > 0) {
                    uint32_t k, kn = flen < sizeof(fRxCtrlBarRaw) ?
                                    flen : (uint32_t)sizeof(fRxCtrlBarRaw);
                    for (k = 0; k < kn; k++)
                        fRxCtrlBarRaw[k] = fr[k];
                    fRxCtrlBarRawLen = flen;
                }
            } else if (subtype == 0x90) {
                fRxCtrlBa++;
            } else if (subtype == IEEE80211_FC0_SUBTYPE_ACK) {
                fRxCtrlAck++;
            } else if (subtype == IEEE80211_FC0_SUBTYPE_RTS) {
                fRxCtrlRts++;
            } else if (subtype == IEEE80211_FC0_SUBTYPE_CTS) {
                fRxCtrlCts++;
            } else {
                fRxCtrlOther++;
            }
            fRxCtrlLastFc = (uint32_t)fc0 | ((uint32_t)fr[1] << 8);
            fRxCtrlLastLen = flen;
            fRxCtrlLastRxd1 = rxd1;
        }
        if (type == IEEE80211_FC0_TYPE_MGT &&
            subtype == IEEE80211_FC0_SUBTYPE_BEACON) {
            fRxBeacons++;
            gMtkIcmp.bcn_tick = mach_absolute_time();
            /* P5 own-AP beacon/TIM diagnostic: identify the associated BSS
             * (addr2 == ic_bss->ni_bssid) and test the TIM bit for our AID.
             * Lets us distinguish AP-side PS buffering (TIM bit set and
             * reply right after the beacon/DTIM) from chip TX/RX delay. */
            if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
                fIc->ic_bss != NULL && flen >= 36 &&
                (fIc->ic_bss->ni_bssid[0] | fIc->ic_bss->ni_bssid[1] |
                 fIc->ic_bss->ni_bssid[2] | fIc->ic_bss->ni_bssid[3] |
                 fIc->ic_bss->ni_bssid[4] | fIc->ic_bss->ni_bssid[5]) != 0 &&
                memcmp(fr + 10, fIc->ic_bss->ni_bssid, 6) == 0) {
                uint64_t bnow = mach_absolute_time();
                uint64_t gap = 0;
                uint32_t p = 36;
                uint16_t aid = (uint16_t)IEEE80211_AID(fIc->ic_bss->ni_associd);

                if (gMtkIcmp.own_bcn_tick != 0 &&
                    bnow >= gMtkIcmp.own_bcn_tick)
                    gap = bnow - gMtkIcmp.own_bcn_tick;
                if (gap != 0) {
                    if (gMtkIcmp.own_bcn_min_gap == 0 ||
                        gap < gMtkIcmp.own_bcn_min_gap)
                        gMtkIcmp.own_bcn_min_gap = gap;
                    if (gap > gMtkIcmp.own_bcn_max_gap)
                        gMtkIcmp.own_bcn_max_gap = gap;
                    gMtkIcmp.own_bcn_last_gap = gap;
                    if (gap < 80000000ULL)
                        gMtkIcmp.own_bcn_gap_lt80++;
                    else if (gap < 120000000ULL)
                        gMtkIcmp.own_bcn_gap_80_120++;
                    else if (gap < 180000000ULL)
                        gMtkIcmp.own_bcn_gap_120_180++;
                    else
                        gMtkIcmp.own_bcn_gap_gt180++;
                }
                gMtkIcmp.own_bcn_tick = bnow;
                gMtkIcmp.own_bcn_count++;
                if (hw_ts_ok) {
                    if (gMtkIcmp.own_bcn_hw_ts != 0) {
                        uint32_t hwg = hw_ts - gMtkIcmp.own_bcn_hw_ts;
                        gMtkIcmp.own_bcn_hw_gap = hwg;
                        if (gMtkIcmp.own_bcn_hw_min == 0 ||
                            hwg < gMtkIcmp.own_bcn_hw_min)
                            gMtkIcmp.own_bcn_hw_min = hwg;
                        if (hwg > gMtkIcmp.own_bcn_hw_max)
                            gMtkIcmp.own_bcn_hw_max = hwg;
                    }
                    gMtkIcmp.own_bcn_hw_ts = hw_ts;
                    {
                        int32_t boff = (int32_t)((uint32_t)(bnow / 1000ULL) - hw_ts);
                        if (!gMtkIcmp.off_ref_valid) {
                            gMtkIcmp.off_ref = boff;
                            gMtkIcmp.off_ref_valid = 1;
                            gMtkIcmp.tsf_off_min_us = boff;
                            gMtkIcmp.tsf_off_max_us = boff;
                            gMtkIcmp.tsf_off_n = 1;
                            gMtkIcmp.off_rej = 0;
                        } else {
                            int32_t rel = boff - gMtkIcmp.off_ref;
                            if (rel > -20000 && rel < 20000) {
                                if (boff < gMtkIcmp.tsf_off_min_us)
                                    gMtkIcmp.tsf_off_min_us = boff;
                                if (boff > gMtkIcmp.tsf_off_max_us)
                                    gMtkIcmp.tsf_off_max_us = boff;
                                if (gMtkIcmp.tsf_off_n < 1000000U)
                                    gMtkIcmp.tsf_off_n++;
                                gMtkIcmp.off_ref = boff;
                                gMtkIcmp.off_rej = 0;
                            } else {
                                gMtkIcmp.off_rej++;
                                if (gMtkIcmp.off_rej > 10) {
                                    gMtkIcmp.off_ref = boff;
                                    gMtkIcmp.tsf_off_min_us = boff;
                                    gMtkIcmp.tsf_off_max_us = boff;
                                    gMtkIcmp.tsf_off_n = 1;
                                    gMtkIcmp.off_rej = 0;
                                }
                            }
                        }
                    }
                }
                while (p + 2 <= flen) {
                    uint8_t tag = fr[p], tlen = fr[p + 1];
                    if (p + 2 + tlen > flen)
                        break;
                    if (tag == 5 && tlen >= 4) {   /* TIM IE */
                        uint8_t dcnt = fr[p + 2];
                        uint8_t bctrl = fr[p + 4];
                        uint32_t tset = 0;
                        if (dcnt == 0)
                            gMtkIcmp.own_bcn_dtim_count++;
                        if (aid != 0) {
                            uint32_t boff = (uint32_t)(bctrl & 0x7f) * 2;
                            uint32_t byteidx = aid / 8;
                            if (byteidx >= boff) {
                                uint32_t bi = 3 + byteidx - boff;
                                if (bi < tlen &&
                                    ((fr[p + 2 + bi] >> (aid % 8)) & 1)) {
                                    gMtkIcmp.own_bcn_tim_count++;
                                    tset = 1;
                                }
                            }
                        }
                        gMtkIcmp.last_tim_aid = aid;
                        gMtkIcmp.last_tim_bctrl = bctrl;
                        gMtkIcmp.last_tim_dcnt = dcnt;
                        gMtkIcmp.last_tim_set = tset;
                        break;
                    }
                    p += 2 + tlen;
                }
            }
        }
        else if (type == IEEE80211_FC0_TYPE_MGT &&
                 subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP)
            fRxProbeResp++;
        else
            fRxOtherKinds++;
        if (type == IEEE80211_FC0_TYPE_MGT &&
            subtype == IEEE80211_FC0_SUBTYPE_AUTH)
            fRxAuthResp++;
        else if (type == IEEE80211_FC0_TYPE_MGT &&
                 subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP)
            fRxAssocResp++;
        if (type == IEEE80211_FC0_TYPE_MGT &&
            subtype == IEEE80211_FC0_SUBTYPE_ACTION) {
            uint32_t an = flen < sizeof(fActBuf) ? flen : (uint32_t)sizeof(fActBuf);
            fRxAction++;
            fActCount++;
            fActLen = flen;
            if (fr[1] & IEEE80211_FC1_PROTECTED)
                memset(fActBuf, 0, sizeof(fActBuf));
            else
                memcpy(fActBuf, fr, an);
            if (!(fr[1] & IEEE80211_FC1_PROTECTED) && flen >= 24 + 9) {
                const uint8_t *ap = fr + 24;
                if (ap[0] == IEEE80211_CATEG_BA &&
                    ap[1] == IEEE80211_ACTION_ADDBA_RESP) {
                    uint16_t pm = (uint16_t)(ap[5] | ((uint16_t)ap[6] << 8));
                    fBaRespN++;
                    fBaRespStatus = (uint32_t)(ap[3] | ((uint16_t)ap[4] << 8));
                    fBaRespTid = (pm >> 2) & 0xf;
                    fBaRespBufsz = (pm >> 6) & 0x3ff;
                    fBaRespPolicy = (pm >> 1) & 1;
                    fBaRespAmsdu = pm & 1;
                    fBaRespTimeout = (uint32_t)(ap[7] | ((uint16_t)ap[8] << 8));
                }
            }
        }
        if ((rxd[4] & 0x3) != 0) {
            uint32_t fmt = rxd[4] & 0x3;
            uint32_t cap = flen < sizeof(fAmsduDbgRaw) ? flen : (uint32_t)sizeof(fAmsduDbgRaw);
            uint32_t seq = 0;
            fRxAmsdu++;
            fAmsduDbgN++;
            fAmsduDbgRxd4 = rxd[4];
            fAmsduDbgRxd2 = rxd2;
            fAmsduDbgFc = (uint32_t)fr[0] | ((uint32_t)fr[1] << 8);
            fAmsduDbgLen = flen;
            fAmsduDbgHdr = (uint32_t)ieee80211_get_hdrlen((const struct ieee80211_frame *)fr);
            memcpy(fAmsduDbgRaw, fr, cap);
            fAmsduFmt[fmt]++;
            if (rxd2 & (1U << 23))
                fAmsduErrBit++;
            if (rxd3 & (1U << 22))
                fAmsduRxd3Bit++;
            if (flen >= 24)
                seq = ((uint32_t)fr[22] | ((uint32_t)fr[23] << 8)) >> 4;
            fAmsduLastSeq[fmt] = seq;
            fAmsduLastLen[fmt] = flen;
            fAmsduLastRxd2[fmt] = rxd2;
            fAmsduLastRxd1[fmt] = rxd1;
            fAmsduHistSeq[fAmsduHistIdx & 15] = seq;
            fAmsduHistFmt[fAmsduHistIdx & 15] = fmt;
            fAmsduHistLen[fAmsduHistIdx & 15] = flen;
            fAmsduHistIdx++;
            if (fr[0] & 0x80) {
                uint32_t qoff = ((fr[1] & 0x03) == 0x03) ? 30 : 24;
                if (qoff + 2 <= flen && !(fr[qoff] & 0x80))
                    fAmsduNoQbit++;
            } else {
                fAmsduNoQbit++;
            }
        }
        if ((rxd2 & (1U << 30)) == 0)
            fRxAmpdu++;
        if (type == IEEE80211_FC0_TYPE_DATA) {
            if (fr[0] & 0x80) {
                uint32_t qoff = ((fr[1] & 0x03) == 0x03) ? 30 : 24;
                uint8_t qtid = (qoff + 2 <= flen) ? (fr[qoff] & 0x0f) : 0;
                if (qoff + 2 <= flen) {
                    /* QoS Control byte 0: bits 5-6 Ack Policy, bit 7
                     * A-MSDU Present (byte 1 is TXOP/queue-size). */
                    uint8_t qc0 = fr[qoff];
                    uint8_t apol = (qc0 >> 5) & 0x3;
                    fQosAckPol[apol]++;
                    if (qc0 & 0x80)
                        fQosAmsduBit++;
                }
                if (qtid == 0 && flen >= 24) {
                    uint16_t sn = (uint16_t)(fr[22] | ((uint16_t)fr[23] << 8)) >> 4;
                    if (fHwDbg) {
                        fSnTr[fSnTrIdx & 15] = sn;
                        fSnTrFl[fSnTrIdx & 15] = (uint8_t)((hwdec ? 1 : 0) |
                            (((rxd2 & (1U << 30)) == 0) ? 2 : 0));
                        fSnTrIdx++;
                    }
                    bool advance = true;
                    if (fSnLastValid) {
                        int16_t d = (int16_t)((sn - fSnLast) & 0xfff);
                        if (d > 0x800) d -= 0x1000;
                        if (d == 1)
                            fSnOk++;
                        else if (d == 0)
                            fSnDup++;
                        else if (d > 0) {
                            fSnGap++;
                            fSnGapMiss += (uint32_t)(d - 1);
                        } else {
                            fSnBack++;
                            advance = false; /* keep newest SN: late/dup
                                frame must not make the next in-order frame
                                look like a huge gap (diagnostic only) */
                        }
                    }
                    if (advance) {
                        fSnLast = sn;
                        fSnLastValid = true;
                    }
                }
                fRxQosData++;
                if (qtid < 8) {
                    fRxTid[qtid]++;
                    if ((rxd2 & (1U << 30)) == 0) {
                        fRxTidAmpdu[qtid]++;
                        if (rxd3 & (1U << 28))
                            fRxRxd3More++;
                        else
                            fRxRxd3End++;
                    }
                }
                fRxWidxLast = rxd1 & 0x3ff;
            } else {
                fRxNonQosData++;
            }
            if (hw_ts_ok && gMtkIcmp.pending && gMtkIcmp.req_tick != 0 &&
                (fr[1] & IEEE80211_FC1_DIR_FROMDS) &&
                !(fr[4] & 0x01)) {
                gMtkIcmp.reply_hw_ts = hw_ts;
                gMtkIcmp.icmp_reply_hw_ts = hw_ts;
                gMtkIcmp.icmp_reply_tsf_lo = readTsfLo();
                gMtkIcmp.hw_have_rx = 1;
                {
                    uint64_t rnow = mach_absolute_time();
                    gMtkIcmp.reply_poll_gap_us = (uint32_t)(fPollGapLast / 1000ULL);
                    gMtkIcmp.reply_poll_age_us = fLastPollTick != 0 &&
                        rnow >= fLastPollTick ?
                        (uint32_t)((rnow - fLastPollTick) / 1000ULL) : 0;
                }
            }
            fRxData++;
            if (fr[1] & 0x20)
                fRxMoreData++;
            if (rxd3 & (1U << 27))
                fRxPsStat++;
            fRxDataRssi = rssi_dbm;
            fRxDataRateV0 = fRxRateV0;
            {
                /* P7 diagnostics: rate histogram of data frames (P-RXV v0)
                 * and A-MPDU aggregation (PPDU = same MACTIME timestamp). */
                uint32_t rv0 = fRxRateV0;
                uint32_t rmode = (rv0 >> 24) & 0xf;
                uint32_t rmcs = rv0 & 0x7f;
                uint32_t rnsts = ((rv0 >> 7) & 0x7) + 1;
                uint32_t rbw = (rv0 >> 12) & 0x7;
                if ((rxd1 & (1U << 13)) == 0) {
                    fRxRateLegacy++;
                } else if (rmode == 4) {
                    if (rbw == 2 && rnsts == 2 && rmcs <= 9) {
                        fRxRateVht80_2ss[rmcs]++;
                        if ((rv0 >> 15) & 0x3)
                            fRxRateVht80_2ssSgi++;
                    } else {
                        fRxRateVhtOther++;
                    }
                } else if (rmode == 2) {
                    fRxRateHt++;
                } else {
                    fRxRateLegacy++;
                }
                if (hw_ts_ok && (rxd2 & (1U << 30)) == 0) {
                    if (!fRxAggTsValid) {
                        fRxAggTsValid = 1;
                        fRxAggLastTs = hw_ts;
                        fRxAggPpdu++;
                        fRxAggCur = 1;
                    } else if (hw_ts != fRxAggLastTs) {
                        uint32_t dd = hw_ts - fRxAggLastTs; /* us */
                        if (dd < 25U)
                            fRxAggDeltaB[0]++;
                        else if (dd < 60U)
                            fRxAggDeltaB[1]++;
                        else if (dd < 150U)
                            fRxAggDeltaB[2]++;
                        else if (dd < 400U)
                            fRxAggDeltaB[3]++;
                        else
                            fRxAggDeltaB[4]++;
                        if (fRxAggCur > fRxAggMax)
                            fRxAggMax = fRxAggCur;
                        fRxAggPpdu++;
                        fRxAggCur = 1;
                        fRxAggLastTs = hw_ts;
                    } else {
                        fRxAggSameTs++;
                        fRxAggCur++;
                    }
                    fRxAggMpdu++;
                }
            }
            if (fHwCrypto && hwdec)
                fRxHwdec++;
            if (fr[1] & IEEE80211_FC1_PROTECTED)
                fRxProt++;
            else if (flen >= sizeof(struct ieee80211_frame)) {
                uint32_t hlen = ieee80211_get_hdrlen((const struct ieee80211_frame *)fr);
                if (hlen >= sizeof(struct ieee80211_frame) && hlen + 15 <= flen) {
                    int kind = mtk_eapol_kind(fr + hlen, flen - hlen);
                    if (kind > 0) {
                        fRxEapol++;
                        fRxEapolKind[kind - 1]++;
                        noteEvent("EAPOL rx k%u len=%u st=%u",
                                  (unsigned)kind, (unsigned)(flen - hlen),
                                  fIc != NULL ? (unsigned)fIc->ic_state : 9u);
                    }
                }
            }
            if (fRxDataLen == 0) {
                fRxDataLen = flen;
                fRxDataFc = (uint32_t)fc0 | ((uint32_t)fr[1] << 8);
            }
        }

        if (fRxFrames == 1) {
            uint32_t n = flen > sizeof(fRxFrame) ? sizeof(fRxFrame) : flen;
            memcpy(fRxRxd, rxd, sizeof(fRxRxd));
            fRxFrameOff = off;
            fRxFrameLen = flen;
            fRxFrameChfreq = chan;
            memcpy(fRxFrame, fr, n);
            fRxSsid[0] = '\0';
            if (type == IEEE80211_FC0_TYPE_MGT &&
                (subtype == IEEE80211_FC0_SUBTYPE_BEACON ||
                 subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP) && flen >= 38) {
                uint32_t p = 36;    /* 24B hdr + 12B fixed params */
                while (p + 2 <= flen) {
                    uint8_t tag = fr[p], tlen = fr[p + 1];
                    if (p + 2 + tlen > flen)
                        break;
                    if (tag == IEEE80211_ELEMID_SSID && tlen > 0 && tlen <= 32) {
                        for (i = 0; i < tlen; i++) {
                            uint8_t c = fr[p + 2 + i];
                            fRxSsid[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
                        }
                        fRxSsid[tlen] = '\0';
                        break;
                    }
                    p += 2 + tlen;
                }
            }
            fRxFrameRssi = rssi_dbm;
        }
        if (type == IEEE80211_FC0_TYPE_MGT &&
            (subtype == IEEE80211_FC0_SUBTYPE_BEACON ||
             subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP) &&
            flen >= 24) {
            rememberBssChan(fr + 10, chan);
        }
        if (fInjectRx && type == IEEE80211_FC0_TYPE_MGT &&
            (subtype == IEEE80211_FC0_SUBTYPE_BEACON ||
             subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP ||
             subtype == IEEE80211_FC0_SUBTYPE_ACTION ||
             (fIc != NULL && fIc->ic_state >= IEEE80211_S_AUTH &&
              (subtype == IEEE80211_FC0_SUBTYPE_AUTH ||
               subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP ||
               subtype == IEEE80211_FC0_SUBTYPE_DEAUTH ||
               subtype == IEEE80211_FC0_SUBTYPE_DISASSOC)))) {
            rxInjectNet80211(fr, flen, chan, rssi_dbm, false, NULL);
        } else if (fInjectRx && type == IEEE80211_FC0_TYPE_DATA &&
                   fIc != NULL && fIc->ic_state == IEEE80211_S_RUN) {
#ifdef MTK_DIAG
            uint64_t pt0 = mach_absolute_time();
#endif
            rxInjectNet80211(fr, flen, chan, rssi_dbm,
                             fHwCrypto && hwdec, batch);
#ifdef MTK_DIAG
            {
                uint64_t pd = mach_absolute_time() - pt0;
                if (pd > fRxParseDurMax)
                    fRxParseDurMax = pd;
                fRxParseDurSum += pd;
                fRxParseDurN++;
            }
#endif
            fRxDataInjected++;
        }
    }
}

/* P3 scan: inject one received 802.11 beacon/probe-resp frame into net80211. */
void MtkMwx::
rxInjectNet80211(const uint8_t *fr, uint32_t flen, uint8_t chan, int rssi_dbm,
                 bool hwdec, struct mbuf_list *batch)
{
    struct ieee80211com *ic = fIc;
    struct ieee80211_rxinfo rxi;
    struct ieee80211_node *ni;
    struct ieee80211_frame *wh;
    struct mbuf_list ml = MBUF_LIST_INITIALIZER();
    struct mbuf_list *mlp = batch != NULL ? batch : &ml;
    mbuf_t m;
    int rssi_norm;
#ifdef MTK_DIAG
    uint64_t bd0 = mach_absolute_time();
#endif

    if (ic == NULL || fr == NULL || flen < sizeof(struct ieee80211_frame) ||
        flen > MT_RX_ASM_MAX) {
        fRxInjectFail++;
        return;
    }
#ifdef MTK_DIAG
    {
        uint64_t at0 = mach_absolute_time();
        m = getController() != NULL ? getController()->allocatePacket((UInt32)flen) : NULL;
        {
            uint64_t ad = mach_absolute_time() - at0;
            if (ad > fRxAllocDurMax)
                fRxAllocDurMax = ad;
            fRxAllocDurSum += ad;
        }
    }
#else
    m = getController() != NULL ? getController()->allocatePacket((UInt32)flen) : NULL;
#endif
    if (m == NULL) {
        fRxInjectFail++;
        return;
    }
    if (mbuf_data(m) != NULL && mbuf_len(m) >= flen) {
#ifdef MTK_DIAG
        uint64_t ct0 = mach_absolute_time();
#endif
        memcpy(mbuf_data(m), fr, flen);
#ifdef MTK_DIAG
        fRxCopyDurSum += mach_absolute_time() - ct0;
        ct0 = mach_absolute_time();
#endif
        mbuf_setdata(m, mbuf_data(m), flen);
        mbuf_pkthdr_setlen(m, flen);
        mbuf_setlen(m, flen);
#ifdef MTK_DIAG
        fRxSetDurSum += mach_absolute_time() - ct0;
#endif
    } else {
        /* Large frame (A-MSDU > 2 KB): allocatePacket returns a
         * multi-segment mbuf chain; copy through the chain. */
#ifdef MTK_DIAG
        uint64_t ct0 = mach_absolute_time();
#endif
        if (mbuf_copyback(m, 0, (size_t)flen, fr, MBUF_WAITOK) != 0) {
            mbuf_freem(m);
            fRxInjectFail++;
            return;
        }
        mbuf_pkthdr_setlen(m, flen);
#ifdef MTK_DIAG
        fRxCopyDurSum += mach_absolute_time() - ct0;
#endif
    }

    memset(&rxi, 0, sizeof(rxi));
    rssi_norm = rssi_dbm - MTK_MIN_DBM;
    if (rssi_norm < 0)
        rssi_norm = 0;
    if (rssi_norm > (int)ic->ic_max_rssi)
        rssi_norm = (int)ic->ic_max_rssi;
    rxi.rxi_rssi = (uint8_t)rssi_norm;
    rxi.rxi_chan = chan;

    wh = mtod(m, struct ieee80211_frame *);
    if (hwdec && (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA) {
        /* MT7922 hw decrypts and strips CCMP IV+MIC; OpenBSD mwx clears
         * the Protected bit so input_hwdecrypt() does not strip again. */
        if (wh->i_fc[1] & IEEE80211_FC1_PROTECTED)
            wh->i_fc[1] &= ~IEEE80211_FC1_PROTECTED;
        rxi.rxi_flags |= IEEE80211_RXI_HWDEC;
    }
#ifdef MTK_DIAG
    {
        uint64_t bn0 = mach_absolute_time();
        ni = ieee80211_find_rxnode(ic, wh);
        fRxNodeDurSum += mach_absolute_time() - bn0;
    }
#else
    ni = ieee80211_find_rxnode(ic, wh);
#endif
    if (ni == NULL) {
        mbuf_freem(m);
        fRxInjectFail++;
        return;
    }
#ifdef MTK_DIAG
    fRxPrepDurSum += mach_absolute_time() - bd0;
#endif
    /* In STA mode ieee80211_node_join_bss() copies the scan node into
     * ic->ic_bss, while management frames (e.g. ADDBA Request Action from
     * the AP) are looked up by BSSID in the scan tree and would be handled
     * on the stale scan node.  That made net80211 store the RX BA agreement
     * on the tree node while data frames use ic_bss, so A-MPDU reordering
     * never ran for data (out-of-order MPDUs -> TCP gaps/loss -> ~2MB/s).
     * Deliver Action frames from our BSS to ic_bss once associated. */
    if (ni != ic->ic_bss && ic->ic_bss != NULL &&
        ic->ic_state >= IEEE80211_S_ASSOC &&
        (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_MGT &&
        (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK) == IEEE80211_FC0_SUBTYPE_ACTION &&
        flen >= IEEE80211_ADDR_LEN * 3) {
        const uint8_t *fp = (const uint8_t *)wh;
        if (IEEE80211_ADDR_EQ(fp + 10, ic->ic_bss->ni_bssid) ||
            IEEE80211_ADDR_EQ(fp + 16, ic->ic_bss->ni_bssid)) {
            ieee80211_release_node(ic, ni);
            ni = ieee80211_ref_node(ic->ic_bss);
            fActionBssFix++;
        }
    }
#ifdef MTK_DIAG
    {
        uint64_t it0 = mach_absolute_time();
        ieee80211_inputm(&ic->ic_if, m, ni, &rxi, mlp);
        {
            uint64_t id = mach_absolute_time() - it0;
            if (id > fRxInputmDurMax)
                fRxInputmDurMax = id;
            fRxInputmDurSum += id;
            fRxTimedN++;
        }
    }
    {
        uint64_t br0 = mach_absolute_time();
        ieee80211_release_node(ic, ni);
        fRxRelDurSum += mach_absolute_time() - br0;
    }
#else
    ieee80211_inputm(&ic->ic_if, m, ni, &rxi, mlp);
    ieee80211_release_node(ic, ni);
#endif
    if (batch == NULL)
        if_input(&ic->ic_if, mlp);
    fRxInjected++;
}


/*
 * P3 scan test: trigger one hw scan, inject received beacon/probe responses
 * into net80211 while ic_state == SCAN, then summarize scan-result nodes.
 * Must run after ieee80211_ifattach()/ieee80211_media_init().
 */
int MtkMwx::
mwxScanTest(struct ieee80211com *ic, bool leaveScan)
{
    int rs, done = 0, t = 0, poll_iters = 0;

    if (fHwType == MWX_HW_MT7925) {
        hwProp("MtkHwScan", "skipped-mt7925");
        return EIO;
    }
    char ss[224];
    struct ieee80211_node *ni;
    char list[200];
    int nscan = 0, li = 0;

    if (ic == NULL)
        return EINVAL;
    fIc = ic;
    /* reset per-scan statistics */
    fScanRuns++;
    fScanDoneCount = 0;
    fScanDoneEid = 0;
    fScanDoneLen = 0;
    fRxFrames = 0;
    fRxBeacons = 0;
    fRxProbeResp = 0;
    fRxOtherKinds = 0;
    fRxAuthResp = 0;
    fRxAssocResp = 0;
    fRxAction = 0;
    fRxAmsdu = 0;
    fRxAmpdu = 0;
    fActCount = 0;
    fActLen = 0;
    memset(fActBuf, 0, sizeof(fActBuf));
    fBaStarts = fBaStops = 0;
    fBaLastTid = fBaLastSsn = fBaLastWin = 0;
    fBaLastRv = 0;
    fBaLastSt = 0;
    fBaRespN = fBaRespStatus = fBaRespTid = fBaRespBufsz = 0;
    fBaRespPolicy = fBaRespAmsdu = fBaRespTimeout = 0;
    fActionBssFix = 0;
    memset(fQosAckPol, 0, sizeof(fQosAckPol));
    fSnOk = fSnDup = fSnGap = fSnBack = fSnGapMiss = 0;
    fSnLast = 0;
    fSnLastValid = false;
    fRxAllocDurMax = fRxAllocDurSum = 0;
    fRxInputmDurMax = fRxInputmDurSum = 0;
    fRxParseDurMax = fRxParseDurSum = 0;
    fRxParseDurN = 0;
    fRxTimedN = 0;
    fRxPrepDurSum = fRxNodeDurSum = fRxRelDurSum = 0;
    fRxCopyDurSum = fRxSetDurSum = 0;
    fRxLoopDurSum = fRxLoopDurMax = 0;
    fRxLoopN = 0;
    fIfInputDurSum = 0;
    fIfInputDurN = 0;
    fTxRssiAvg = 0;
    fTxRateLevel = 0;
    fTxRateBad = 0;
    fTxRateGood = 0;
    fRxData = 0;
    fRxDataLen = 0;
    fRxDataFc = 0;
    fRxDataInjected = 0;
    fRxFrameOff = 0;
    fRxFrameLen = 0;
    fRxFrameRssi = 0;
    fRxFrameChfreq = 0;
    fRxSsid[0] = '\0';
    fRxInjected = 0;
    fRxInjectFail = 0;
    fDataRxCount = 0;
    fDataRxFrames = 0;
    fMcuEvCount = 0;
    fMcuWanFrames = 0;
    fMcuOtherPkts = 0;
    fEid0Count = 0;
    fEid0Len = 0;
    memset(fEidHist, 0, sizeof(fEidHist));
    memset(fExtHist, 0, sizeof(fExtHist));
    ic->ic_state = IEEE80211_S_SCAN;
    fInjectRx = true;
    rs = mcuHwScan(ic);
    if (rs == 0) {
        for (t = 0; t < 140; t++) {
            mcuPollRx();
            rxPollDataRing();
            if (fScanDoneCount > 0)
                break;
            IOSleep(50);
        }
        poll_iters = t;
        done = fScanDoneCount > 0;
        (void)mcuHwScanCancel();
        for (t = 0; t < 10; t++) {
            mcuPollRx();
            rxPollDataRing();
            IOSleep(50);
        }
    }
    fInjectRx = false;

    hwProp("MtkHwScan", rs == 0 ? "ok" : "unavailable:send");
    if (done) {
        snprintf(ss, sizeof(ss), "ok (eid=0x%x)", (unsigned)fScanDoneEid);
        hwProp("MtkScanDone", ss);
    } else {
        hwProp("MtkScanDone", "unavailable:timeout");
    }
    snprintf(ss, sizeof(ss), "%u (frames=%u)", (unsigned)fDataRxCount,
             (unsigned)fDataRxFrames);
    hwProp("MtkScanFrames", ss);
    {
        uint32_t r0dma = regRead(MT_RX_FWDL_RING_BASE + MT_DMA_DMA_IDX);
        uint32_t r2dma = regRead(MT_RX_DATA_RING_BASE + MT_DMA_DMA_IDX);
        uint32_t r4dma = regRead(MT_RX_MCU_RING_BASE + MT_DMA_DMA_IDX);
        uint32_t sta = regRead(MT_WFDMA0_HOST_INT_STA);
        char hex[96];
        int j, hn = 0;

        if (fScanDoneLen > 24) {
            hn = (int)(fScanDoneLen - 24);
            if (hn > 24)
                hn = 24;
            if (hn > (int)sizeof(fScanDoneHdr) - 24)
                hn = (int)sizeof(fScanDoneHdr) - 24;
        }
        for (j = 0; j < hn; j++)
            snprintf(hex + j * 2, 3, "%02x", fScanDoneHdr[24 + j]);
        hex[hn * 2] = '\0';
        snprintf(ss, sizeof(ss),
                 "runs=%u iters=%d ms=%d r0=%u r2=%u r4=%u sta=%08x ev=%u wan=%u oth=%u inj=%u fail=%u",
                 (unsigned)fScanRuns, poll_iters, poll_iters * 50, (unsigned)r0dma,
                 (unsigned)r2dma, (unsigned)r4dma, (unsigned)sta,
                 (unsigned)fMcuEvCount, (unsigned)fMcuWanFrames,
                 (unsigned)fMcuOtherPkts, (unsigned)fRxInjected,
                 (unsigned)fRxInjectFail);
        hwProp("MtkScanDiag", ss);
        snprintf(ss, sizeof(ss), "len=%u rxd24=%s", (unsigned)fScanDoneLen, hex);
        hwProp("MtkScanEv", ss);
        {
            char eh[160];
            int el = 0, k;

            eh[0] = '\0';
            for (k = 0; k < 256; k++) {
                if (fEidHist[k] == 0)
                    continue;
                if (el > (int)sizeof(eh) - 16)
                    break;
                el += snprintf(eh + el, sizeof(eh) - (size_t)el, "%s%02x=%u",
                               el ? "," : "", k, (unsigned)fEidHist[k]);
            }
            hwProp("MtkScanEids", eh[0] ? eh : "none");
            el = 0;
            eh[0] = '\0';
            for (k = 0; k < 256; k++) {
                if (fExtHist[k] == 0)
                    continue;
                if (el > (int)sizeof(eh) - 16)
                    break;
                el += snprintf(eh + el, sizeof(eh) - (size_t)el, "%s%02x=%u",
                               el ? "," : "", k, (unsigned)fExtHist[k]);
            }
            hwProp("MtkScanExts", eh[0] ? eh : "none");
        }
    }
    {
        char rx[224];
        snprintf(rx, sizeof(rx), "%u beacon=%u probe=%u other=%u injected=%u fail=%u",
                 (unsigned)fRxFrames, (unsigned)fRxBeacons, (unsigned)fRxProbeResp,
                 (unsigned)fRxOtherKinds, (unsigned)fRxInjected, (unsigned)fRxInjectFail);
        hwProp("MtkRxFrames", rx);
        if (fRxFrames > 0) {
            snprintf(rx, sizeof(rx),
                     "off=%u len=%u rssi=%d chfreq=%u rxd1=%08x rxd2=%08x rxd3=%08x fc=%02x%02x ssid=%s",
                     (unsigned)fRxFrameOff, (unsigned)fRxFrameLen,
                     (int)fRxFrameRssi, (unsigned)fRxFrameChfreq,
                     (unsigned)fRxRxd[1], (unsigned)fRxRxd[2],
                     (unsigned)fRxRxd[3], fRxFrame[0], fRxFrame[1], fRxSsid);
            hwProp("MtkRxFrame", rx);
        } else {
            hwProp("MtkRxFrame", "none");
        }
    }
    /* summarize net80211 scan-result nodes */
    list[0] = '\0';
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        char s2[33];
        int j, k;

        if (ni->ni_esslen == 0)
            continue;
        nscan++;
        if (nscan <= 4 && li < (int)sizeof(list) - 48) {
            k = ni->ni_esslen > 32 ? 32 : ni->ni_esslen;
            for (j = 0; j < k; j++) {
                uint8_t c = ni->ni_essid[j];
                s2[j] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
            }
            s2[k] = '\0';
            li += snprintf(list + li, sizeof(list) - (size_t)li, "%s%s(ch%u,rssi=%d)",
                           li ? " | " : "", s2,
                           (unsigned)ieee80211_chan2ieee(ic, ni->ni_chan),
                           (int)ni->ni_rssi + MTK_MIN_DBM);
        }
    }
    hwProp("MtkScanNodes", nscan ? list : "none");
    XYLog("%s: P3 scan hw_scan=%d done=%d eid=0x%x rx=%u frames=%u nodes=%d inj=%u fail=%u\n",
          __FUNCTION__, rs, done, (unsigned)fScanDoneEid,
          (unsigned)fDataRxCount, (unsigned)fDataRxFrames, nscan,
          (unsigned)fRxInjected, (unsigned)fRxInjectFail);
    if (!leaveScan)
        ic->ic_state = IEEE80211_S_INIT;
    return rs;
}

/* Drain new entries from one RX ring; record MCU response bytes for waiters. */
int MtkMwx::
mcuPollRing(MwxDmaQueue *q, MwxDmaBuf *b)
{
    struct mtk_mwx_desc *d = (struct mtk_mwx_desc *)q->desc.vaddr;
    int n = 0;

    if (d == NULL || b->vaddr == NULL || q->count == 0)
        return 0;
    for (;;) {
        uint32_t last = regRead(q->regbase + MT_DMA_DMA_IDX) % q->count;
        uint32_t idx = q->cons;
        uint32_t ctrl, plen, ptype = 0xffffffff, pflag = 10;
        uint8_t *buf;

        if (idx == last)
            break;
        ctrl = le32toh(d[idx].ctrl);
        plen = (ctrl >> MT_DMA_CTL_SD_LEN0_SHIFT) & MT_DMA_CTL_SD_LEN_MASK;
        buf = (uint8_t *)b->vaddr + (size_t)idx * MT_RX_BUF_SIZE;
        if (plen > 0 && plen <= MT_RX_BUF_SIZE) {
            uint32_t r0 = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                          ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
            ptype = r0 >> 27;           /* MT_RXD0_PKT_TYPE_GET */
            pflag = (r0 >> 16) & 0x0f;  /* MT_RXD0_PKT_FLAG */
        }

        /* Refill the reserved slot at prod and advance the producer index
         * (mwx_queue_fill semantics: one slot always stays empty), then
         * release this entry BEFORE dispatching it. Frame injection below
         * can re-enter the driver (net80211 -> new_state -> MCU wait ->
         * mcuPollRx -> mcuPollRing); if the entry were still owned by the
         * consumer, the nested poll would re-read and re-inject the same
         * frame forever (stack overflow / double fault). */
        {
            uint32_t p = q->prod;
            d[p].buf0 = (uint32_t)(b->paddr + (uint64_t)p * MT_RX_BUF_SIZE);
            d[p].buf1 = 0;
            d[p].info = 0;
            d[p].ctrl = htole32(mtk_rx_desc_ctrl(fHwType, MT_RX_BUF_SIZE));
            __sync_synchronize();
            q->prod = (p + 1) % q->count;
            regWrite(q->regbase + MT_DMA_CPU_IDX, q->prod);
        }
        q->cons = (idx + 1) % q->count;
        n++;

        if (plen > 0 && plen <= MT_RX_BUF_SIZE) {
            if (ptype < 16)
                fMcuPtype[ptype]++;
            if (ptype == 0) {
                if (fHwType != MWX_HW_MT7925)
                    mtkParseTxs(buf, plen);
                else
                    (void)mwx7925HandleTxs(buf, plen, true);
            } else if (ptype == 6) {
                if (fHwType != MWX_HW_MT7925) {
                    if (fTxFreeRawLen == 0) {
                        uint32_t rn = plen < sizeof(fTxFreeRaw) ? plen : (uint32_t)sizeof(fTxFreeRaw);
                        memcpy(fTxFreeRaw, buf, rn);
                        fTxFreeRawLen = plen;
                    }
                    mtkParseTxFree(buf, plen);
                } else {
                    (void)mwx7925HandleTxFree(buf, plen);
                }
            } else if (ptype == 7 && pflag == 0x1) {
                /* PKT_TYPE_RX_EVENT with flag 1 = PKT_TYPE_NORMAL_MCU:
                 * an 802.11 frame on an MCU ring (same reclassification as
                 * Linux mt7921_queue_rx_skb). */
                fMcuWanFrames++;
                if (fHwType != MWX_HW_MT7925)
                    rxParseFrame(buf, plen, q->regbase, NULL);
                else
                    (void)mwx7925HandleRxPacket(buf, plen);
            } else if (ptype == 7) {
                fMcuEvCount++;
            } else if (ptype == 2 || ptype == 8) {
                fMcuWanFrames++;
                if (fHwType != MWX_HW_MT7925)
                    rxParseFrame(buf, plen, q->regbase, NULL);
                else
                    (void)mwx7925HandleRxPacket(buf, plen);
            } else {
                fMcuOtherPkts++;
            }
        }
        if (fHwType == MWX_HW_MT7925 && plen <= MT_RX_BUF_SIZE &&
            plen >= MWX7925_MCU_RX_MIN_ROUTE_BYTES &&
            ptype == 7 && pflag != 0x1) {
            /* P10-2r: Connac3 MCU event/response path.
             * Layout: [32-byte HW rxd (8 dwords)][12-byte mcu_rxd][payload],
             * prefix 44 bytes; patch sem/finish responses may be as short as
             * 41 bytes (result byte at offset 40).  Parsing follows
             * Linux mt7925_mcu_parse_response via Mwx7925McuRx.h. */
            struct Mwx7925McuRxFrameInfo fi;
            if (mwx7925McuRxClassify(buf, plen, &fi)) {
                fEidHist[fi.eid]++;
                fExtHist[fi.extEid]++;
                if (fi.eid == 0x00) {
                    if (fEid0Count == 0) {
                        uint32_t n0 = plen > sizeof(fEid0Buf) ?
                            (uint32_t)sizeof(fEid0Buf) : plen;
                        memcpy(fEid0Buf, buf, n0);
                        fEid0Len = plen;
                        fEid0Ring = q->regbase;
                    }
                    fEid0Count++;
                }
                if (fi.eid == MCU_EVENT_SCAN_DONE ||
                    fi.eid == MCU_EVENT_SCHED_SCAN_DONE ||
                    fi.eid == MCU_UNI_EVENT_SCAN_DONE) {
                    if (fScanDoneCount == 0) {
                        uint32_t nn = plen > sizeof(fScanDoneHdr) ?
                            (uint32_t)sizeof(fScanDoneHdr) : plen;
                        memcpy(fScanDoneHdr, buf, nn);
                        fScanDoneLen = plen;
                    }
                    fScanDoneCount++;
                    fScanDoneEid = fi.eid;
                    {
                        struct Mwx7925ScanDoneInfo sdi;
                        if (mwx7925ParseScanDoneEvent(buf, plen, &sdi)) {
                            if (sdi.hasBasic) {
                                fMt7925ScanBeacons = sdi.beaconScanNum;
                                fMt7925ScanSeqDone = sdi.seqNum;
                            }
                        }
                    }
                    fMt7925ScanDone = true;
                    fMt7925ScanDones++;
                }
                if (fi.eid == MWX7925_MCU_UNI_EVENT_HIF_CTRL) {
                    struct Mwx7925HifCtrlEvent he;
                    if (mwx7925ParseHifCtrlEvent(buf, plen, &he) &&
                        he.found) {
                        fMt7925HifEvents++;
                        if (he.suspend)
                            fMt7925HifIdle = 1;
                        else
                            fMt7925HifResumed = 1;
                    }
                }
                if (!fMcuDbgSet) {
                    memcpy(fMcuDbgHdr, buf + MWX7925_MCU_RXD_BASE_SIZE,
                           sizeof(fMcuDbgHdr));
                    fMcuDbgLen = plen;
                    fMcuDbgSet = true;
                }
                if (fi.eid == 0xf0) {
                    if (fMcuCoredump == 0 && fFwLoaded && fDmaInited &&
                        !fInReinit && !fCrashPending) {
                        fCrashPending = true;
                        fCrashReason = 1;
                        noteEvent("FWCD st=%u scan=%u a=%u",
                                  fIc ? (unsigned)fIc->ic_state : 9u,
                                  fScanActive ? 1u : 0u,
                                  (unsigned)fInNewState);
                    }
                    fMcuCoredump++;
                }
                if (!fi.unsolicited && fi.seq != 0 && fi.seq < 16 &&
                    fi.eid != 0xf0 &&
                    fi.eid != MCU_EVENT_SCAN_DONE &&
                    fi.eid != MCU_EVENT_SCHED_SCAN_DONE &&
                    fMcuWaitCmd[fi.seq] != 0 &&
                    fMcuWaitDone[fi.seq] == 0) {
                    struct Mwx7925McuRxOutcome ro;
                    int pr = mwx7925McuParseResponse(fMcuWaitCmd[fi.seq],
                                                     fi.seq, buf, plen,
                                                     false, &ro);
                    if (pr != MWX7925_MCU_RX_EAGAIN) {
                        uint8_t s = fi.seq;
                        if (pr == MWX7925_MCU_RX_OK) {
                            if (ro.hasPatchRet)
                                fMcuWaitInt[s] = ro.patchRet;
                            else if (ro.hasUniStatus)
                                fMcuWaitInt[s] = ro.uniStatus;
                            else
                                fMcuWaitInt[s] = 0;
                            if (ro.payloadLen > 0 &&
                                ro.payloadOffset >= MWX7925_MCU_RX_MIN_ROUTE_BYTES &&
                                ro.payloadOffset + ro.payloadLen <= plen) {
                                uint32_t rn_len = ro.payloadLen;
                                uint32_t rn = rn_len > sizeof(fMcuWaitRsp[s]) ?
                                    (uint32_t)sizeof(fMcuWaitRsp[s]) : rn_len;
                                uint32_t cp = rn_len > sizeof(fMcuRespBuf) ?
                                    (uint32_t)sizeof(fMcuRespBuf) : rn_len;
                                memcpy(fMcuRespBuf, buf + ro.payloadOffset, cp);
                                fMcuRespLen = cp;
                                memcpy(fMcuWaitRsp[s], buf + ro.payloadOffset, rn);
                                fMcuWaitRspLen[s] = (uint8_t)rn;
                            } else {
                                fMcuRespLen = 0;
                                fMcuWaitRspLen[s] = 0;
                            }
                            fMcuWaitErr[s] = 0;
                            fMcuWaitDone[s] = 1;
                        } else {
                            fMcuWaitErr[s] = (pr == MWX7925_MCU_RX_EINVAL) ?
                                EINVAL : EIO;
                            fMcuWaitInt[s] = 0;
                            fMcuRespLen = 0;
                            fMcuWaitRspLen[s] = 0;
                            fMcuWaitDone[s] = 1;
                        }
                    }
                }
            }
        } else if (fHwType != MWX_HW_MT7925 &&
                   plen >= MTK_MCU_RXD_SIZE + sizeof(struct mtk_mcu_rxd) &&
            plen <= MT_RX_BUF_SIZE && ptype == 7 && pflag != 0x1) {
            /* Layout (Linux mt76_connac2_mcu_rxd / OpenBSD mwx_mcu_rxd):
             * [24-byte HW rxd (6 dwords)][12-byte mcu_rxd][tlv payload].
             * Short responses (e.g. PATCH_SEM_CONTROL) are exactly 36 bytes:
             * the status byte is stored in the 4th dword of mcu_rxd
             * (buffer offset 32); Linux reads it with
             * skb_pull(sizeof(rxd) - 4), OpenBSD via the m_prepend(4) hack. */
            const uint32_t hdrlen = MTK_MCU_RXD_SIZE + sizeof(struct mtk_mcu_rxd);
            struct mtk_mcu_rxd *rxd = (struct mtk_mcu_rxd *)(buf + MTK_MCU_RXD_SIZE);
            uint8_t seq = rxd->seq & 0x0f;
            uint32_t mint = 0;

            if (ptype == 7) {
                fEidHist[rxd->eid]++;
                fExtHist[rxd->ext_eid]++;
                if (rxd->eid == 0x00) {
                    if (fEid0Count == 0) {
                        uint32_t n0 = plen > sizeof(fEid0Buf) ? sizeof(fEid0Buf) : plen;
                        memcpy(fEid0Buf, buf, n0);
                        fEid0Len = plen;
                        fEid0Ring = q->regbase;
                    }
                    fEid0Count++;
                }
            }
            if (rxd->eid == MCU_EVENT_SCAN_DONE ||
                rxd->eid == MCU_EVENT_SCHED_SCAN_DONE ||
                rxd->eid == MCU_UNI_EVENT_SCAN_DONE) {
                if (fScanDoneCount == 0) {
                    uint32_t nn = plen > sizeof(fScanDoneHdr) ? sizeof(fScanDoneHdr) : plen;
                    memcpy(fScanDoneHdr, buf, nn);
                    fScanDoneLen = plen;
                }
                fScanDoneCount++;
                fScanDoneEid = rxd->eid;
            }
            if (!fMcuDbgSet) {
                memcpy(fMcuDbgHdr, buf + MTK_MCU_RXD_SIZE, sizeof(fMcuDbgHdr));
                fMcuDbgLen = plen;
                fMcuDbgSet = true;
            }
            if (plen > hdrlen) {
                mint = buf[hdrlen];
            } else if (plen >= hdrlen) {
                mint = buf[hdrlen - 4];
            }
            if (seq < 16 && fMcuWaitCmd[seq] == MCU_CMD_PATCH_SEM_CONTROL &&
                plen >= hdrlen) {
                /* Linux always uses offset 32 for PATCH_SEM_CONTROL */
                mint = buf[hdrlen - 4];
            }
            if (rxd->eid == 0xf0) {
                /* MCU_EVENT_COREDUMP: firmware exception dump; never treat
                 * it as a command response (its payload is arbitrary). */
                if (fMcuCoredump == 0 && fFwLoaded && fDmaInited &&
                    !fInReinit && !fCrashPending) {
                    fCrashPending = true;
                    fCrashReason = 1;
                    noteEvent("FWCD st=%u scan=%u a=%u",
                              fIc ? (unsigned)fIc->ic_state : 9u,
                              fScanActive ? 1u : 0u,
                              (unsigned)fInNewState);
                }
                fMcuCoredump++;
            }
            if (rxd->seq != 0 && rxd->seq < 16 &&
                rxd->eid != 0xf0 &&
                rxd->eid != MCU_EVENT_SCAN_DONE &&
                rxd->eid != MCU_EVENT_SCHED_SCAN_DONE &&
                !(rxd->option & MCU_UNI_CMD_UNSOLICITED_EVENT) &&
                fMcuWaitCmd[rxd->seq] != 0 && fMcuWaitDone[rxd->seq] == 0) {
                uint8_t s = rxd->seq;
                if (plen > hdrlen) {
                    uint32_t rn_len = plen - hdrlen;
                    uint32_t rn = rn_len > sizeof(fMcuWaitRsp[s]) ?
                                  (uint32_t)sizeof(fMcuWaitRsp[s]) : rn_len;
                    if (rn_len > sizeof(fMcuRespBuf))
                        rn_len = sizeof(fMcuRespBuf);
                    memcpy(fMcuRespBuf, buf + hdrlen, rn_len);
                    fMcuRespLen = rn_len;
                    memcpy(fMcuWaitRsp[s], buf + hdrlen, rn);
                    fMcuWaitRspLen[s] = (uint8_t)rn;
                } else {
                    fMcuRespLen = 0;
                    fMcuWaitRspLen[s] = 0;
                }
                fMcuWaitInt[s] = mint;
                fMcuWaitDone[s] = 1;
            }
        }
    }
    return n;
}

/*
 * Before the firmware is downloaded, MCU responses arrive on RX ring 0
 * (MT_RX_FWDL_RING_BASE, HOST_RX_DONE_INT_STS0 "Rx mcu", OpenBSD sc_rxfwdlq);
 * after firmware start they arrive on RX ring 4 (MT_RX_MCU_RING_BASE,
 * HOST_RX_DONE_INT_STS4 "Rx mcu after fw downloaded", sc_rxmcuq).
 * MT7902 has no MCU-WA ring: its 512-entry RX ring0 is shared by Rx Event
 * and Tx Done, so only ring0 is polled (MwxDmaLayout.h).
 */
int MtkMwx::
mcuPollRx()
{
    struct MwxDmaLayout dl = mwxDmaLayout(fHwType);
    int n = 0;

    n += mcuPollRing(&fDmaRxFwdl, &fRxBufFwdl);
    if (dl.hasMcuWaRing)
        n += mcuPollRing(&fDmaRxMcu, &fRxBufMcu);
    return n;
}

int MtkMwx::
mcuSendCmd(uint32_t cmd, const void *data, size_t len)
{
    struct mtk_mcu_txd txd;
    uint8_t seq;
    size_t tot;

    seq = ++fMcuSeq & 0x0f;
    if (seq == 0)
        seq = ++fMcuSeq & 0x0f;
    fMcuWaitDone[seq] = 0;
    fMcuWaitInt[seq] = 0;
    fMcuWaitErr[seq] = 0;
    fMcuWaitCmd[seq] = cmd;
    fMcuWaitRspLen[seq] = 0;
    memset(fMcuWaitRsp[seq], 0, sizeof(fMcuWaitRsp[seq]));
    fMcuRespLen = 0;

    if (fHwType == MWX_HW_MT7925) {
        /* P10-2r: Connac3 MCU TXD.  TXD1 uses HDR_FORMAT_CMD at bits 15:14
         * (1<<14) without Connac2 LONG_FORMAT bit31; UNI option follows
         * mwx7925McuUniOption() (QUERY_ACK/EXT_ACK, ACK clear for
         * HIF_CTRL/CHIP_CONFIG, TESTMODE 0x2/0x6). */
        uint8_t txdBuf[MWX7925_MCU_TXD_SIZE];   /* 64B max (UNI 48B) */
        uint32_t txdLen;
        if (cmd & MWX7925_MCU_CMD_UNI_BIT) {
            if (len > 0xffffu - MWX7925_MCU_UNI_TXD_SIZE)
                return EIO;
            txdLen = MWX7925_MCU_UNI_TXD_SIZE;
            mwx7925McuFillUniTxd(txdBuf, cmd, (uint16_t)len, seq);
        } else {
            if (len > 0xffffu - MWX7925_MCU_TXD_SIZE)
                return EIO;
            txdLen = MWX7925_MCU_TXD_SIZE;
            mwx7925McuFillTxd(txdBuf, cmd, (uint16_t)len, seq);
        }
        if (!txRingSend(&fDmaTxMcu, txdBuf, txdLen, data, len))
            return EIO;
        return seq;
    }

    if (cmd & MCU_CMD_FIELD_UNI) {
        /* Unified command descriptor: struct mwx_uni_txd (48 bytes) */
        struct mtk_uni_txd {
            uint32_t txd[8];
            uint16_t len;
            uint16_t cid;
            uint8_t reserved, pkt_type, frag_n, seq;
            uint16_t checksum;
            uint8_t s2d_index, option;
            uint8_t reserved2[4];
        } __attribute__((packed, aligned(4)));
        struct mtk_uni_txd utxd;

        memset(&utxd, 0, sizeof(utxd));
        tot = sizeof(utxd) + len;
        utxd.txd[0] = htole32((uint32_t)(tot & MT_TXD0_TX_BYTES_MASK) | MT_TX_TYPE_CMD |
                              MT_TXD0_Q_IDX(MT_TX_MCU_PORT_RX_Q0));
        utxd.txd[1] = htole32(MT_TXD1_LONG_FORMAT | MT_HDR_FORMAT_CMD);
        utxd.len = htole16((uint16_t)(tot - 32));
        utxd.cid = htole16((uint16_t)(cmd & MCU_CMD_FIELD_ID_MASK));
        utxd.pkt_type = MCU_PKT_ID;
        utxd.seq = seq;
        utxd.s2d_index = CMD_S2D_IDX_H2N;
        utxd.option = MCU_CMD_UNI_EXT_ACK;   /* non-7925: EXT_ACK */
        if (!txRingSend(&fDmaTxMcu, &utxd, sizeof(utxd), data, len))
            return EIO;
        return seq;
    }

    memset(&txd, 0, sizeof(txd));
    tot = sizeof(txd) + len;

    txd.txd[0] = htole32((uint32_t)(tot & MT_TXD0_TX_BYTES_MASK) | MT_TX_TYPE_CMD |
                         MT_TXD0_Q_IDX(MT_TX_MCU_PORT_RX_Q0));
    txd.txd[1] = htole32(MT_TXD1_LONG_FORMAT | MT_HDR_FORMAT_CMD);
    txd.len = htole16((uint16_t)(tot - 32));
    txd.pq_id = htole16(MCU_PQ_ID(MT_TX_PORT_IDX_MCU, MT_TX_MCU_PORT_RX_Q0));
    txd.pkt_type = MCU_PKT_ID;
    txd.seq = seq;
    txd.cid = (uint8_t)(cmd & MCU_CMD_FIELD_ID_MASK);
    txd.ext_cid = (uint8_t)MCU_GET_EXT_CMD(cmd);
    txd.s2d_index = CMD_S2D_IDX_H2N;
    if (txd.ext_cid || (cmd & MCU_CMD_FIELD_CE)) {
        txd.set_query = (cmd & MCU_CMD_FIELD_QUERY) ? MCU_Q_QUERY : MCU_Q_SET;
        txd.ext_cid_ack = txd.ext_cid ? 1 : 0;
    } else {
        txd.set_query = MCU_Q_NA;
    }

    if (!txRingSend(&fDmaTxMcu, &txd, sizeof(txd), data, len))
        return EIO;
    return seq;
}

int MtkMwx::
mcuSendCmdNoWait(uint32_t cmd, const void *data, size_t len)
{
    int seq = mcuSendCmd(cmd, data, len);

    if (seq >= 0 && seq < 16) {
        /* No-wait commands (e.g. MT7925 NIC_POWER_CTRL restart) must not
         * leave a pending wait slot: responses are not expected and a later
         * mcuSendCmd must not reuse the stale slot. */
        fMcuWaitCmd[seq] = 0;
        fMcuWaitDone[seq] = 0;
        fMcuWaitInt[seq] = 0;
        fMcuWaitErr[seq] = 0;
        fMcuWaitRspLen[seq] = 0;
    }
    return seq;
}

int MtkMwx::
mcuWaitResp(uint8_t seq, uint32_t *val, int timeoutMs)
{
    int t;

    for (t = 0; t < timeoutMs; t++) {
        mcuPollRx();
        pollIrqAck();
        if (fMcuWaitDone[seq]) {
            int werr;
            fMcuWaitDone[seq] = 0;
            fMcuWaitCmd[seq] = 0;
            werr = fMcuWaitErr[seq];
            fMcuWaitErr[seq] = 0;
            fMcuTimeoutStreak = 0;
            if (werr != 0)
                return werr;
            if (val != NULL)
                *val = fMcuWaitInt[seq];
            return 0;
        }
        IODelay(500);
    }
    fMcuWaitCmd[seq] = 0;
    fMcuWaitErr[seq] = 0;
    if (!fInReinit && !fSuspended && fFwLoaded && fDmaInited) {
        fMcuTimeouts++;
        fMcuTimeoutStreak++;
        if (!fCrashPending && (fMcuCoredump > 0 || fMcuTimeoutStreak >= 2)) {
            fCrashPending = true;
            fCrashReason = fMcuCoredump > 0 ? 1 : 3;
            noteEvent("MCUTO n=%u st=%u cd=%u",
                      (unsigned)fMcuTimeoutStreak,
                      fIc ? (unsigned)fIc->ic_state : 9u,
                      (unsigned)fMcuCoredump);
        }
    }
    return ETIMEDOUT;
}

int MtkMwx::
mcuSendWait(uint32_t cmd, const void *data, size_t len, uint32_t *val)
{
    int seq, rv;

    seq = mcuSendCmd(cmd, data, len);
    if (seq < 0)
        return seq;
    rv = mcuWaitResp((uint8_t)seq, val, 3000);
    return rv;
}

int MtkMwx::
mcuSemCtrl(bool get)
{
    uint32_t op = htole32(get ? 1U : 0U);
    uint32_t sem = 0;
    int rv = mcuSendWait(MCU_CMD_PATCH_SEM_CONTROL, &op, sizeof(op), &sem);

    if (rv != 0)
        return rv;
    if (fHwType == MWX_HW_MT7925) {
        /* Connac3 patch semaphore result byte:
         * get: 1 = PATCH_IS_DL (already downloaded, skip patch work),
         *      2 = PATCH_NOT_DL_SEM_SUCCESS -> 0, else EAGAIN;
         * release: 3 = PATCH_REL_SEM_SUCCESS -> 0, else EAGAIN. */
        if (get) {
            if (sem == 1)
                return 1;
            return (sem == 2) ? 0 : EAGAIN;
        }
        return (sem == 3) ? 0 : EAGAIN;
    }
    if (get)
        return (sem == 2) ? 0 : (sem == 1 ? -1 : EAGAIN);   /* PATCH_NOT_DL_SEM_SUCCESS */
    return (sem == 3) ? 0 : EAGAIN;                          /* PATCH_REL_SEM_SUCCESS */
}

int MtkMwx::
mcuInitDownload(uint32_t addr, uint32_t len, uint32_t mode)
{
    uint32_t req[3];
    uint32_t cmd;

    if (fHwType == MWX_HW_MT7925) {
        uint8_t r8[12];
        mwx7925FwFillInitDownloadReq(r8, addr, len, mode);
        return mcuSendWait(mwx7925FwInitDownloadCmd(addr), r8, sizeof(r8), NULL);
    }
    req[0] = htole32(addr);
    req[1] = htole32(len);
    req[2] = htole32(mode);
    cmd = (addr == 0x200000 || addr == 0x900000) ? MCU_CMD_PATCH_START_REQ
                                                 : MCU_CMD_TARGET_ADDRESS_LEN_REQ;
    return mcuSendWait(cmd, req, sizeof(req), NULL);
}

int MtkMwx::
mcuSendFirmware(const uint8_t *data, size_t len, size_t maxLen)
{
    while (len > 0) {
        size_t cur = len > maxLen ? maxLen : len;
        if (!txRingSend(&fDmaTxFwdl, NULL, 0, data, cur))
            return EIO;
        data += cur;
        len -= cur;
    }
    return 0;
}

int MtkMwx::
mcuSendFirmwareMt7925(const uint8_t *data, size_t len, size_t maxLen)
{
    /* FW_SCATTER chunks are raw frames on the FWDL ring (no TXD, no wait),
     * but Linux mt7925_mcu_fill_message still advances the MCU sequence
     * counter for every message, matching WTLWireless sendScatter(). */
    if (maxLen == 0)
        return EINVAL;
    while (len > 0) {
        size_t cur = len > maxLen ? maxLen : len;
        fMcuSeq = (uint8_t)((fMcuSeq + 1) & 0x0f);
        if (fMcuSeq == 0)
            fMcuSeq = (uint8_t)((fMcuSeq + 1) & 0x0f);
        if (!txRingSend(&fDmaTxFwdl, NULL, 0, data, cur))
            return EIO;
        data += cur;
        len -= cur;
    }
    return 0;
}

int MtkMwx::
mcuStartPatch()
{
    uint8_t req[4] = { 0, 0, 0, 0 };
    return mcuSendWait(MCU_CMD_PATCH_FINISH_REQ, req, sizeof(req), NULL);
}

int MtkMwx::
mcuStartFirmware(uint32_t addr, uint32_t option)
{
    uint32_t req[2];
    req[0] = htole32(option);
    req[1] = htole32(addr);
    return mcuSendWait(MCU_CMD_FW_START_REQ, req, sizeof(req), NULL);
}

/*
 * P2 B8: read MAC address + PHY capabilities (efuse via MCU).
 * Ported from OpenBSD mt7921_mcu_get_nic_capability():
 *   request: MCU_CE_CMD_GET_NIC_CAPAB (no payload)
 *   response payload: {le16 n_elements, le16 pad} then n TLVs
 *   {le32 type, le32 len, data[len]} (for mt7921/7922 len excludes header).
 * MT_NIC_CAP_MAC_ADDR (7) carries the 6-byte station MAC;
 * MT_NIC_CAP_PHY (8) is struct mwx_connac_phy_cap (nss at [4], hw_path [10]).
 */
int MtkMwx::
mcuGetNicCapability()
{
    const uint8_t *p, *end;
    uint16_t n;
    int rv, i;
    char diag[96];

    hwProp("MtkNicCap", "probing");
    if (fHwType == MWX_HW_MT7925) {
        /* P10-2t: Connac3 NIC capability via UNI CHIP_CONFIG/NIC_CAPA,
         * matching Linux mt7925_mcu_get_nic_capability / WTLWireless
         * MtkScan.cpp (ev + 44) / mt7925-macos itlmt7925_m3.cpp. */
        uint8_t req[8];
        struct Mwx7925NicCapInfo cap;

        mwx7925CapFillNicCapaReq(req);
        rv = mcuSendWait(MWX7925_MCU_UNI_CMD_CHIP_CONFIG, req, sizeof(req), NULL);
        if (rv != 0) {
            snprintf(diag, sizeof(diag), "unavailable:send(%d)", rv);
            hwProp("MtkNicCap", diag);
            MTK_ERR("%s: MT7925 NIC_CAPA send failed (%d)\n", __FUNCTION__, rv);
            return rv;
        }
        if (!mwx7925ParseNicCap(fMcuRespBuf, fMcuRespLen, &cap)) {
            snprintf(diag, sizeof(diag), "unavailable:short(%u)",
                     (unsigned)fMcuRespLen);
            hwProp("MtkNicCap", diag);
            XYLog("%s: MT7925 NIC_CAPA short response (%u bytes)\n",
                  __FUNCTION__, (unsigned)fMcuRespLen);
            return EINVAL;
        }
        if (cap.hasMacAddr) {
            memcpy(fRealMac, cap.macAddr, 6);
            fHaveMac = true;
        }
        if (cap.hasPhy) {
            fNicNss = cap.nss;
            fNicHwPath = cap.hwPath;
        }
        if (fHaveMac) {
            snprintf(diag, sizeof(diag), "%02x:%02x:%02x:%02x:%02x:%02x",
                     fRealMac[0], fRealMac[1], fRealMac[2],
                     fRealMac[3], fRealMac[4], fRealMac[5]);
            hwProp("MtkMac", diag);
            snprintf(diag, sizeof(diag), "ok (n=%u nss=%u path=0x%x)",
                     (unsigned)cap.tlvCount, (unsigned)fNicNss,
                     (unsigned)fNicHwPath);
            hwProp("MtkNicCap", diag);
            {
                char extd[128];
                snprintf(extd, sizeof(extd),
                         "6g=%u/%u he=%u eht=%u ant=0x%x chip=%016llx eml=0x%x trunc=%u",
                         (unsigned)cap.has6g, (unsigned)cap.sixG,
                         (unsigned)cap.he, (unsigned)cap.eht,
                         (unsigned)cap.antennaMask,
                         (unsigned long long)cap.chipCap,
                         (unsigned)cap.emlCap, (unsigned)cap.truncated);
                hwProp("MtkNicCapExt", extd);
            }
            XYLog("%s: MT7925 NIC cap ok: MAC %02x:%02x:%02x:%02x:%02x:%02x nss=%u hw_path=0x%x tlvs=%u trunc=%u\n",
                  __FUNCTION__, fRealMac[0], fRealMac[1], fRealMac[2],
                  fRealMac[3], fRealMac[4], fRealMac[5],
                  (unsigned)fNicNss, (unsigned)fNicHwPath,
                  (unsigned)cap.tlvCount, (unsigned)cap.truncated);
            return 0;
        }
        snprintf(diag, sizeof(diag), "unavailable:no-mac(n=%u len=%u)",
                 (unsigned)cap.tlvCount, (unsigned)fMcuRespLen);
        hwProp("MtkNicCap", diag);
        XYLog("%s: MT7925 NIC_CAPA: no MAC TLV (n=%u len=%u trunc=%u)\n",
              __FUNCTION__, (unsigned)cap.tlvCount,
              (unsigned)fMcuRespLen, (unsigned)cap.truncated);
        return ENOENT;
    }
    rv = mcuSendWait(MCU_CE_CMD_GET_NIC_CAPAB, NULL, 0, NULL);
    if (rv != 0) {
        snprintf(diag, sizeof(diag), "unavailable:send(%d)", rv);
        hwProp("MtkNicCap", diag);
        MTK_ERR("%s: GET_NIC_CAPAB failed (%d)\n", __FUNCTION__, rv);
        return rv;
    }
    if (fMcuRespLen < 4) {
        snprintf(diag, sizeof(diag), "unavailable:short(%u)", (unsigned)fMcuRespLen);
        hwProp("MtkNicCap", diag);
        XYLog("%s: GET_NIC_CAPAB empty response (%u bytes)\n", __FUNCTION__, (unsigned)fMcuRespLen);
        return EINVAL;
    }
    n = (uint16_t)(fMcuRespBuf[0] | ((uint16_t)fMcuRespBuf[1] << 8));
    p = fMcuRespBuf + 4;
    end = fMcuRespBuf + fMcuRespLen;
    for (i = 0; i < (int)n; i++) {
        uint32_t type, len;
        if (p + 8 > end)
            break;
        type = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        len  = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
               ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        p += 8;
        if (len > (uint32_t)(end - p))
            break;
        if (type == MT_NIC_CAP_MAC_ADDR && len >= 6) {
            memcpy(fRealMac, p, 6);
            fHaveMac = true;
        } else if (type == MT_NIC_CAP_PHY && len >= 12) {
            fNicNss = p[4];
            fNicHwPath = p[10];
        }
        p += len;
    }
    if (fHaveMac) {
        snprintf(diag, sizeof(diag), "%02x:%02x:%02x:%02x:%02x:%02x",
                 fRealMac[0], fRealMac[1], fRealMac[2],
                 fRealMac[3], fRealMac[4], fRealMac[5]);
        hwProp("MtkMac", diag);
        snprintf(diag, sizeof(diag), "ok (n=%u nss=%u path=0x%x)",
                 (unsigned)n, (unsigned)fNicNss, (unsigned)fNicHwPath);
        hwProp("MtkNicCap", diag);
        XYLog("%s: NIC cap ok: MAC %02x:%02x:%02x:%02x:%02x:%02x nss=%u hw_path=0x%x\n",
              __FUNCTION__, fRealMac[0], fRealMac[1], fRealMac[2],
              fRealMac[3], fRealMac[4], fRealMac[5],
              (unsigned)fNicNss, (unsigned)fNicHwPath);
        return 0;
    }
    snprintf(diag, sizeof(diag), "unavailable:no-mac(n=%u len=%u)",
             (unsigned)n, (unsigned)fMcuRespLen);
    hwProp("MtkNicCap", diag);
    XYLog("%s: GET_NIC_CAPAB: no MAC TLV (n=%u len=%u)\n", __FUNCTION__,
          (unsigned)n, (unsigned)fMcuRespLen);
    return ENOENT;
}

/*
 * P2 B9: MCU init commands following OpenBSD mwx_init_hardware():
 *   mt7921_mcu_fw_log_2_host(1) — CE command FWLOG_2_HOST (0x000400c5),
 *     payload {ctrl, pad[3]}, fire-and-forget (no response wait).
 *   mt7921_mcu_set_eeprom() — ext command EFUSE_BUFFER_MODE (0x000021ed),
 *     payload {buffer_mode=EE_MODE_EFUSE, format=EE_FORMAT_WHOLE, pad[2]},
 *     waits for the MCU ack (mwx_mcu_send_wait).
 */
int MtkMwx::
mcuFwLog2Host(uint8_t ctrl)
{
    if (fHwType == MWX_HW_MT7925) {
        /* P10-2t: UNI WSYS_CONFIG/FW_LOG_CTRL (12B), wait for response
         * (Linux mt7925_mcu_fw_log_2_host / WTLWireless uniCmd). */
        uint8_t req[12];
        if (!mwx7925CfgBuildFwLog2Host(req, sizeof(req), ctrl, 0))
            return EINVAL;
        return mcuSendWait(MWX7925_MCU_UNI_CMD_WSYS_CONFIG, req,
                           sizeof(req), NULL);
    }
    uint8_t req[4] = { ctrl, 0, 0, 0 };
    int seq = mcuSendCmd(MCU_CE_CMD_FWLOG_2_HOST, req, sizeof(req));
    return seq < 0 ? EIO : 0;
}

int MtkMwx::
mcuSetEeprom()
{
    if (fHwType == MWX_HW_MT7925) {
        /* P10-2t: UNI EFUSE_CTRL/EFUSE_BUFFER_MODE (12B, eeprom=efuse whole),
         * Linux mt7925_mcu_set_eeprom / WTLWireless MtkScan.cpp. */
        uint8_t req[12];
        if (!mwx7925CfgBuildEepromMode(req, sizeof(req)))
            return EINVAL;
        return mcuSendWait(MWX7925_MCU_UNI_CMD_EFUSE_CTRL, req,
                           sizeof(req), NULL);
    }
    uint8_t req[4] = { EE_MODE_EFUSE, EE_FORMAT_WHOLE, 0, 0 };
    return mcuSendWait(MCU_EXT_CMD_EFUSE_BUFFER_MODE, req, sizeof(req), NULL);
}

/*
 * P10-4j: MT7925 EFUSE_CTRL query (Linux mt7925_mcu_read_eeprom): 32-byte
 * request {rsv[4], tag=1, len=28, addr(aligned16), valid=0, data[16]} sent
 * with QUERY bit; response payload (after 44-byte RXD) is
 * {rsv[4], tag, len, ver, addr, valid, size, magic, type, rsv1[4], data[32]}.
 */
int MtkMwx::
mcuFwEfuseReadMt7925(uint32_t off, uint8_t *val)
{
    uint8_t req[32];
    uint32_t addr = off & ~15u;
    uint32_t raddr, valid;
    uint16_t tag;
    int rv;

    if (fHwType != MWX_HW_MT7925 || val == NULL)
        return EINVAL;
    memset(req, 0, sizeof(req));
    mwx7925PutLe16(req + 4, 1u);
    mwx7925PutLe16(req + 6, (uint16_t)(sizeof(req) - 4u));
    mwx7925PutLe32(req + 8, addr);
    rv = mcuSendWait(MWX7925_MCU_UNI_CMD_EFUSE_CTRL |
                     MWX7925_MCU_CMD_QUERY_BIT, req, sizeof(req), NULL);
    if (rv != 0)
        return rv;
    if (fMcuRespLen < 48u + 16u)
        return EIO;
    tag = (uint16_t)(fMcuRespBuf[4] | ((uint16_t)fMcuRespBuf[5] << 8));
    raddr = (uint32_t)fMcuRespBuf[12] |
            ((uint32_t)fMcuRespBuf[13] << 8) |
            ((uint32_t)fMcuRespBuf[14] << 16) |
            ((uint32_t)fMcuRespBuf[15] << 24);
    valid = (uint32_t)fMcuRespBuf[16] |
            ((uint32_t)fMcuRespBuf[17] << 8) |
            ((uint32_t)fMcuRespBuf[18] << 16) |
            ((uint32_t)fMcuRespBuf[19] << 24);
    if ((tag != 1u && tag != 2u) || raddr != addr || valid == 0u)
        return EIO;
    *val = fMcuRespBuf[48u + (off & 15u)];
    return 0;
}

int MtkMwx::
mcuPwrSendMt7925(const uint8_t *req, uint32_t len)
{
    if (fHwType != MWX_HW_MT7925 || req == NULL || len == 0u)
        return EINVAL;
    return mcuSendWait(MWX7925_MCU_UNI_CMD(MWX7925_PWR_UNI_SET_POWER_LIMIT),
                       req, len, NULL);
}

/*
 * P10-4k: read an ACPI integer-array table (MTDS dynamic SAR / MTGS geo
 * offsets) from the Wi-Fi PCI device's ACPI scope (mt7925-macos acpiTable).
 * Returns element count or -1 when unavailable.
 */
int MtkMwx::
mwx7925ReadAcpiTable(const char *name, uint8_t *out, uint32_t max)
{
    OSString *path;
    IORegistryEntry *e;
    IOACPIPlatformDevice *adev;
    OSObject *res = NULL;
    int n = -1;

    if (fPciDev == NULL || name == NULL || out == NULL || max == 0u)
        return -1;
    path = OSDynamicCast(OSString, fPciDev->getProperty("acpi-path"));
    if (path == NULL)
        return -1;
    e = IORegistryEntry::fromPath(path->getCStringNoCopy());
    adev = OSDynamicCast(IOACPIPlatformDevice, e);
    if (adev != NULL && adev->evaluateObject(name, &res) == kIOReturnSuccess) {
        OSArray *a = OSDynamicCast(OSArray, res);
        if (a != NULL && a->getCount() <= max) {
            n = (int)a->getCount();
            for (int i = 0; i < n; i++) {
                OSNumber *v = OSDynamicCast(OSNumber, a->getObject((unsigned)i));
                if (v == NULL) {
                    n = -1;
                    break;
                }
                out[i] = (uint8_t)v->unsigned32BitValue();
            }
        }
    }
    if (res != NULL)
        res->release();
    if (e != NULL)
        e->release();
    return n;
}

/*
 * P10-4m: pick the MT7925 country (ISO alpha-2): boot-arg mtk7922_cc >
 * OS/WCL setCOUNTRY_CODE > AP 802.11d Country IE > "US" default.
 */
void MtkMwx::
mwx7925CountrySelect(char out[3], const char **srcOut)
{
    char boot[4];
    uint8_t norm[2];
    const char *src = "default";

    if (out == NULL)
        return;
    out[0] = 'U';
    out[1] = 'S';
    out[2] = '\0';
    memset(boot, 0, sizeof(boot));
    if (PE_parse_boot_argn("mtk7922_cc", boot, 3) && boot[0] != '\0' &&
        mwx7925PwrNormalizeCountry(boot, norm)) {
        out[0] = (char)norm[0];
        out[1] = (char)norm[1];
        src = "bootarg";
    } else if (fOsCountry[0] != '\0' &&
               mwx7925PwrNormalizeCountry(fOsCountry, norm)) {
        out[0] = (char)norm[0];
        out[1] = (char)norm[1];
        src = "os";
    } else if (fCountryIE[0] != '\0' &&
               mwx7925PwrNormalizeCountry(fCountryIE, norm)) {
        out[0] = (char)norm[0];
        out[1] = (char)norm[1];
        src = "ap-ie";
    }
    if (srcOut != NULL)
        *srcOut = src;
}

/*
 * P10-4m: send UNI SET_DOMAIN_INFO for the selected/requested country using
 * WTLWireless domainChannels: FCC keeps US set; elsewhere adds 12/13 and
 * makes 149-165 passive (DFS passive+radar everywhere).
 */
int MtkMwx::
mwx7925DomainSetup(const char *ccArg)
{
    uint8_t dom[16 + 40 * 8];
    struct Mwx7925ChanDomainArgs da;
    struct Mwx7925ChanDomainChan ch2[13];
    struct Mwx7925ChanDomainChan ch5[25];
    uint8_t c2[13], f2[13], c5[25], f5[25];
    uint8_t n2 = 0, n5 = 0;
    uint8_t norm[2];
    char cc[3] = { 'U', 'S', '\0' };
    const char *src = "arg";
    int32_t dlen;
    int rv = -1;
    int fcc;
    uint32_t i, n;
    char prop[128];

    if (fHwType != MWX_HW_MT7925)
        return -1;
    if (ccArg != NULL) {
        if (mwx7925PwrNormalizeCountry(ccArg, norm)) {
            cc[0] = (char)norm[0];
            cc[1] = (char)norm[1];
        }
    } else {
        mwx7925CountrySelect(cc, &src);
    }
    n = mwx7925PwrDomainChannels((const uint8_t *)cc, c2, f2, c5, f5,
                                 &n2, &n5);
    memset(ch2, 0, sizeof(ch2));
    memset(ch5, 0, sizeof(ch5));
    for (i = 0; i < n2 && i < 13u; i++) {
        ch2[i].hwValue = c2[i];
        ch2[i].flags = f2[i];
    }
    for (i = 0; i < n5 && i < 25u; i++) {
        ch5[i].hwValue = c5[i];
        ch5[i].flags = f5[i];
    }
    memset(&da, 0, sizeof(da));
    da.alpha2[0] = (uint8_t)cc[0];
    da.alpha2[1] = (uint8_t)cc[1];
    da.alpha2[2] = 0;
    da.alpha2[3] = 0;
    da.bw2g = 0; da.bw5g = 3; da.bw6g = 3;
    da.count2g = n2; da.count5g = n5; da.count6g = 0;
    da.ch2g = ch2; da.ch5g = ch5; da.ch6g = NULL;
    dlen = mwx7925ChanDomainBuild(dom, sizeof(dom), &da);
    if (dlen > 0)
        rv = mcuSendWait(MWX7925_MCU_UNI_CMD_SET_DOMAIN_INFO, dom,
                         (size_t)dlen, NULL);
    fcc = mwx7925PwrFccCountry((const uint8_t *)cc) ? 1 : 0;
    if (rv == 0)
        snprintf(prop, sizeof(prop), "ok cc=%s %uch fcc=%d src=%s",
                 cc, (unsigned)n, fcc, src);
    else
        snprintf(prop, sizeof(prop), "unavailable:%d cc=%s %uch fcc=%d src=%s",
                 rv, cc, (unsigned)n, fcc, src);
    hwProp("MtkMt7925Domain", prop);
    return rv;
}

/*
 * P10-4j: best-effort CLC + SKU TX power setup (Linux mt7925_mcu_set_clc /
 * mt7925_mcu_set_rate_txpower; mt7925-macos itlmt7925_pwr.cpp).  Failures
 * are reported in MtkMt7925Pwr and never block scan/join.
 */
int MtkMwx::
mwx7925PwrSetup()
{
    static const uint8_t ch2[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
    };
    static const uint8_t ch5[] = {
        36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64,
        100, 102, 104, 106, 108, 110, 112, 114, 116, 118, 120, 122,
        124, 126, 128, 132, 134, 136, 138, 140, 142, 144, 149, 151,
        153, 155, 157, 159, 161, 165, 167
    };
    static uint8_t clcreq[MWX7925_PWR_CLC_REQ_HDR_BYTES +
                           MWX7925_PWR_CLC_MAX_SEGMENT];
    static uint8_t batch[MWX7925_PWR_SKU_HEADER_BYTES +
                         MWX7925_PWR_SKU_BATCH_MAX * MWX7925_PWR_SKU_ENTRY_BYTES];
    const uint8_t cc00[2] = { '0', '0' };
    char selcc[3];
    const char *selSrc = "default";
    uint8_t ccSel[2];
    uint8_t enc = 0;
    int rvEnc, clcOk = 0, clcTried = 0, skuOk = 0, skuTried = 0;
    int8_t sarPwr[MWX7925_PWR_SAR_RANGES];
    uint8_t dynTbl[128], geoTbl[128];
    int dynVer = 0, geoVer = 0;
    char dg[160];

    if (fHwType != MWX_HW_MT7925)
        return 0;
    hwProp("MtkMt7925Pwr", "probing");
    mwx7925CountrySelect(selcc, &selSrc);
    ccSel[0] = (uint8_t)selcc[0];
    ccSel[1] = (uint8_t)selcc[1];
    {
        int dl = mwx7925ReadAcpiTable("MTDS", dynTbl, sizeof(dynTbl));
        int gl = mwx7925ReadAcpiTable("MTGS", geoTbl, sizeof(geoTbl));
        mwx7925PwrParseSar(dynTbl, dl, geoTbl, gl, sarPwr, &dynVer, &geoVer);
        if (dynVer != 0) {
            snprintf(dg, sizeof(dg),
                     "v%d/%d 2g=%d 5g=%d,%d,%d,%d 6g=%d",
                     dynVer, geoVer, (int)sarPwr[0], (int)sarPwr[1],
                     (int)sarPwr[2], (int)sarPwr[3], (int)sarPwr[4],
                     (int)sarPwr[5]);
            hwProp("MtkMt7925Sar", dg);
        } else {
            hwProp("MtkMt7925Sar",
                   dl < 0 && gl < 0 ? "none (no MTDS/MTGS)" :
                   "none (fallback ceiling 40)");
        }
    }
    rvEnc = mcuFwEfuseReadMt7925(0xa71u, &enc);
    if (rvEnc != 0) {
        snprintf(dg, sizeof(dg), "unavailable:efuse(%d)", rvEnc);
        hwProp("MtkMt7925Pwr", dg);
        return 0;
    }
    enc &= 3u;
    if (fMt7925Clc == NULL || fMt7925ClcLen == 0u) {
        snprintf(dg, sizeof(dg), "unavailable:no-clc-fw(encap=%u)",
                 (unsigned)enc);
        hwProp("MtkMt7925Pwr", dg);
        return 0;
    }
    for (uint8_t idx = 0; idx < 2; idx++) {
        const uint8_t *tbl = NULL;
        uint32_t tblLen = 0;
        uint8_t rule[8];
        int32_t rl;
        if (!mwx7925PwrClcFindTable(fMt7925Clc, fMt7925ClcLen, idx, enc,
                                    &tbl, &tblLen))
            continue;
        clcTried++;
        if (!mwx7925PwrClcFindRule(tbl, tblLen, ccSel, rule) &&
            !(ccSel[0] == '0' && ccSel[1] == '0') &&
            !mwx7925PwrClcFindRule(tbl, tblLen, cc00, rule))
            continue;
        rl = mwx7925PwrBuildClcReq(clcreq, sizeof(clcreq), tbl, tblLen,
                                   rule, (uint8_t)MWX7925_PWR_ENV_INDOOR, idx);
        if (rl > 0 && mcuPwrSendMt7925(clcreq, (uint32_t)rl) == 0)
            clcOk++;
    }
    for (int b = 0; b < 2; b++) {
        bool g2 = (b == 0);
        const uint8_t *list = g2 ? ch2 : ch5;
        uint32_t n = g2 ? (uint32_t)sizeof(ch2) : (uint32_t)sizeof(ch5);
        uint8_t band = g2 ? 1u : 2u;
        for (uint32_t i = 0; i < n; i += MWX7925_PWR_SKU_BATCH_MAX) {
            int8_t limits[MWX7925_PWR_SKU_BATCH_MAX];
            uint32_t num = n - i;
            int32_t bl;
            if (num > MWX7925_PWR_SKU_BATCH_MAX)
                num = MWX7925_PWR_SKU_BATCH_MAX;
            for (uint32_t j = 0; j < num; j++) {
                uint32_t ch = list[i + j];
                uint32_t freq = g2 ? (ch == 14u ? 2484u : 2407u + 5u * ch) :
                                     5000u + 5u * ch;
                int lim = mwx7925PwrSarFor(sarPwr, freq);
                if (lim > 40)
                    lim = 40;       /* 0.5 dBm units: 20 dBm ceiling */
                if (lim < 0)
                    lim = 0;
                limits[j] = (int8_t)(uint8_t)lim;
            }
            bl = mwx7925PwrBuildSkuBatch(batch, sizeof(batch), band,
                                         (i + num) == n, ccSel, list + i,
                                         limits, num);
            skuTried++;
            if (bl > 0 && mcuPwrSendMt7925(batch, (uint32_t)bl) == 0)
                skuOk++;
        }
    }
    snprintf(dg, sizeof(dg),
             "encap=%u cc=%s clc=%d/%d sku=%d/%d fw=%u",
             (unsigned)enc, selcc, clcOk, clcTried, skuOk, skuTried,
             (unsigned)fMt7925ClcLen);
    hwProp("MtkMt7925Pwr", dg);
    XYLog("%s: MT7925 power setup %s\n", __FUNCTION__, dg);
    return 0;
}

/*
 * P10-3a: MT7925 post-firmware pre-init (scan-ready subset), ported from the
 * macOS-verified WTLWireless hwInit()/macInitBand()/devInfo()/domainStage()
 * and mt7925-macos itlmt7925_m3.cpp (m3HwPrep/m3RxFilter) plus OpenBSD
 * mwx_mac_init()/mwx_mac_init_band() MT7925 paths:
 *   - MDP DCR1 max RX len 1536 (bits 15:3) + DCR0 DAMSDU_EN
 *   - per-band TMAC/RMAC/MIB/DMA/WTBLOFF register init for band 0/1 using the
 *     MT7925 band layout (band0 0x820e0000, band1 0x820f0000; TMAC_CTCR0
 *     +0x40f4 etc. via Mwx7925Reg fixed map)
 *   - DEV_INFO_ACTIVE (band_idx=0xff auto, omac 0, link 0) + minimal
 *     BSS_INFO_BASIC station record (bss_idx 0, bmc/sta wcid 19)
 *   - P10-4m dynamic country channel domain via mwx7925DomainSetup()
 *   - RTS threshold 0x92b, RX filter fif 0x80000040 (FILTER_ENABLE|OTHER_BSS)
 *   - radio enable (best-effort).
 * Every register access uses MT7925 addresses; only called when fHwType is
 * MWX_HW_MT7925.  P10-4c enables scan/join when this returns 0.
 */
int MtkMwx::
mwx7925PreInit(struct ieee80211com *ic)
{
    uint8_t req[16];
    uint8_t rxreq[MWX7925_CFG_RX_FILTER_REQ_SIZE];
    uint8_t bss[36];
    int rvDev = -1, rvBss = -1, rvDom = -1, rvRts = -1, rvFlt = -1, rvRadio = -1;
    uint8_t dcr0, dcr1;
    char prop[128];

    if (fHwType != MWX_HW_MT7925 || ic == NULL)
        return 0;
    hwProp("MtkMt7925PreInit", "probing");

    /* 1. MDP RX length; keep hardware de-AMSDU OFF so whole A-MSDU MPDUs
     * reach net80211 (ieee80211_amsdu_decap), same proven policy as the
     * MT7922 path (hardware split payload_format needs extra pad handling). */
    regRmw(MWX7925_MDP_DCR1, 1536u << 3, 0xfff8u);
    regRmw(MWX7925_MDP_DCR0, 0, 1u << 15);
    dcr0 = 0; dcr1 = 0;
    snprintf(prop, sizeof(prop), "dcr0=%08x dcr1=%08x",
             (unsigned)regRead(MWX7925_MDP_DCR0),
             (unsigned)regRead(MWX7925_MDP_DCR1));
    hwProp("MtkMt7925Mdp", prop);
    (void)dcr0; (void)dcr1;

    /* 2. Band MAC register init (MT7925 band0 0x820e0000 / band1 0x820f0000). */
    for (int b = 0; b < 2; b++) {
        uint32_t base = b ? 0x820f0000u : 0x820e0000u;
        /* TMAC_CTCR0: ref time 0x3f, INS_DDLMT_EN | VHT_SMPDU_EN */
        regRmw(base + 0x40f4u, 0x3fu, 0x3fu);
        regRmw(base + 0x40f4u, (1u << 18) | (1u << 17),
               (1u << 18) | (1u << 17));
        /* RMAC MIB rx time reporting */
        regRmw(base + 0x53c4u, 1u << 30, 1u << 30);
        regRmw(base + 0x5380u, 1u << 30, 1u << 30);
        /* MIB TXDUR/RXDUR */
        regRmw(base + 0xd004u, (1u << 8) | (1u << 9),
               (1u << 8) | (1u << 9));
        /* DMA DCR0 max rx len 1536, disable RXD_G5 */
        regRmw(base + 0x7000u, 1536u << 3, 0xfff8u);
        regRmw(base + 0x7000u, 0, 1u << 23);
        /* WTBLOFF RCPI mode 0 / param 3 */
        regRmw(base + 0x9008u, (3u << 30) | (3u << 24),
               (3u << 30) | (3u << 24));
    }
    snprintf(prop, sizeof(prop), "b0_tmac=%08x b1_tmac=%08x b0_dma=%08x b1_dma=%08x",
             (unsigned)regRead(0x820e40f4u), (unsigned)regRead(0x820f40f4u),
             (unsigned)regRead(0x820e7000u), (unsigned)regRead(0x820f7000u));
    hwProp("MtkMt7925MacInit", prop);

    /* 2b. WTBL fixed-rate table idx 14..25 (CCK 1/2/5.5/11, OFDM 6..54)
     * + clear BMC(19)/AP(1) admission counters (WTLWireless hwPrep() /
     * mt7925-macos m3HwPrep; TXWI basicRatesIdx=18 selects OFDM 6M). */
    {
        static const uint16_t rates[12] = {
            0, 1, 2, 3,
            (uint16_t)((1u << 6) | 11), (uint16_t)((1u << 6) | 15),
            (uint16_t)((1u << 6) | 10), (uint16_t)((1u << 6) | 14),
            (uint16_t)((1u << 6) | 9),  (uint16_t)((1u << 6) | 13),
            (uint16_t)((1u << 6) | 8),  (uint16_t)((1u << 6) | 12)
        };
        for (int i = 0; i < 12; i++) {
            regWrite(0x820d43b8u, rates[i]);
            regWrite(0x820d43bcu, 1u << 6);
            regWrite(0x820d43b0u, (1u << 16) | (1u << 31) | (uint32_t)(14 + i));
        }
        for (int w = 0; w < 2; w++) {
            uint32_t wc = w ? (uint32_t)fTxWcid : (uint32_t)MWX_WTBL_RESERVED;
            uint32_t u = regRead(0x820d4380u);
            regWrite(0x820d4380u, (u & ~0xfffu) | wc | (1u << 14));
            (void)regPoll(0x820d4380u, 1u << 31, 0, 50);
        }
        snprintf(prop, sizeof(prop), "itcr=%08x wtbl_upd=%08x",
                 (unsigned)regRead(0x820d43b0u),
                 (unsigned)regRead(0x820d4380u));
        hwProp("MtkMt7925Wtbl", prop);
    }

    /* 3. DEV_INFO_ACTIVE (omac 0, band auto 0xff, link 0) */
    {
        const uint8_t *mac = fHaveMac ? fRealMac : ic->ic_myaddr;
        if (mwx7925CfgBuildDevInfoActive(req, sizeof(req), 0, 0xff, 0, true, mac))
            rvDev = mcuSendWait(MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE, req,
                                MWX7925_CFG_DEV_INFO_REQ_SIZE, NULL);
        snprintf(prop, sizeof(prop), rvDev == 0 ? "ok" : "unavailable:%d", rvDev);
        hwProp("MtkMt7925DevInfo", prop);
    }

    /* 4. Minimal BSS_INFO_BASIC station record (WTLWireless devInfo layout). */
    memset(bss, 0, sizeof(bss));
    bss[0] = 0; /* bss_idx */
    mwx7925TlvWriteHdr(bss + 4, MWX7925_UNI_BSS_INFO_BASIC,
                       (uint16_t)MWX7925_BSS_BASIC_TLV_SIZE);
    bss[8] = 1;                 /* active */
    bss[11] = 0xff;             /* band_idx auto */
    mwx7925PutLe32(bss + 12, MWX7925_BSS_CONN_TYPE_STA);
    bss[16] = 1;                /* conn_state */
    mwx7925PutLe16(bss + 24, 19); /* bmc_tx_wlan_idx */
    mwx7925PutLe16(bss + 30, 19); /* sta_idx */
    rvBss = mcuSendWait(MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE, bss,
                        sizeof(bss), NULL);
    snprintf(prop, sizeof(prop), rvBss == 0 ? "ok" : "unavailable:%d", rvBss);
    hwProp("MtkMt7925BssInfo", prop);

    /* 5. Channel domain (P10-4m: selected country; US default, FCC keeps
     * US set, non-FCC adds 12-13 + passive 149-165; DFS passive+radar). */
    rvDom = mwx7925DomainSetup(NULL);

    /* 6. RTS threshold 0x92b + RX filter enable/other-BSS. */
    if (mwx7925CfgBuildRtsThresh(req, sizeof(req), 0, 0x92bu))
        rvRts = mcuSendWait(MWX7925_MCU_UNI_CMD_BAND_CONFIG, req,
                            MWX7925_CFG_RTS_REQ_SIZE, NULL);
    snprintf(prop, sizeof(prop), rvRts == 0 ? "ok" : "unavailable:%d", rvRts);
    hwProp("MtkMt7925Rts", prop);

    if (mwx7925CfgBuildRxFilter(rxreq, sizeof(rxreq), 0, 0x80000040u, 0, 0))
        rvFlt = mcuSendWait(MWX7925_MCU_UNI_CMD_BAND_CONFIG, rxreq,
                            sizeof(rxreq), NULL);
    snprintf(prop, sizeof(prop), rvFlt == 0 ? "ok" : "unavailable:%d", rvFlt);
    hwProp("MtkMt7925RxFilter", prop);

    /* 7. Radio enable (best effort). */
    if (mwx7925CfgBuildRadioEn(req, sizeof(req), 0, true))
        rvRadio = mcuSendWait(MWX7925_MCU_UNI_CMD_BAND_CONFIG, req,
                              MWX7925_CFG_RADIO_EN_REQ_SIZE, NULL);
    snprintf(prop, sizeof(prop), rvRadio == 0 ? "ok" : "unavailable:%d", rvRadio);
    hwProp("MtkMt7925Radio", prop);

    /* 8. Best-effort CLC + SKU TX power tables (P10-4j/4m). */
    (void)mwx7925PwrSetup();
    {
        char ccSel[3];
        const char *src = "default";
        mwx7925CountrySelect(ccSel, &src);
        memcpy(fMt7925Country, ccSel, 3);
        fMt7925CountryPending = false;
        snprintf(prop, sizeof(prop), "cc=%s src=%s fcc=%d changes=%u",
                 ccSel, src,
                 mwx7925PwrFccCountry((const uint8_t *)ccSel) ? 1 : 0,
                 (unsigned)fMt7925CountryChanges);
        hwProp("MtkMt7925Country", prop);
    }

    {
        bool coreOk = (rvDev == 0 && rvBss == 0 && rvDom == 0 && rvFlt == 0);
        hwProp("MtkMt7925PreInit", coreOk ? "ok" : "partial");
        XYLog("%s: MT7925 preinit dev=%d bss=%d dom=%d rts=%d flt=%d radio=%d\n",
              __FUNCTION__, rvDev, rvBss, rvDom, rvRts, rvFlt, rvRadio);
        return coreOk ? 0 : EIO;
    }
}

/*
 * P10-4c: MT7925 BSS_INFO_UPDATE (basic + sec + rate + qbss + mld + ifs +
 * optional RLM) using Mwx7925Rec.h builders.  Pre-association sends
 * conn_state=1 without RLM; associated updates send conn_state=0 with the
 * operating channel/bandwidth (WTLWireless MtkJoin.cpp bssInfo and
 * mt7925-macos itlmt7925_m3.cpp m3Bss), so firmware knows the peer BSSID,
 * security mode, phymode and channel context before/after STA_REC.
 */
/*
 * P10-4f: finish a translated A-MSDU burst (HDR_TRANS + payloadFormat
 * 3/2/1): the 802.3 subframes were accumulated into a synthetic QoS A-MSDU
 * (26-byte FromDS QoS header + A-MSDU subframes with LLC/SNAP) and are now
 * injected once so net80211's ieee80211_amsdu_decap delivers each MSDU.
 */
void MtkMwx::
mwx7925FlushTransAmsdu()
{
    uint32_t inj0;
    uint16_t qc;

    if (!fMt7925AmsduActive)
        return;
    fMt7925AmsduActive = false;
    if (fMt7925AmsduLen < 26u + 22u || fIc == NULL ||
        fIc->ic_bss == NULL || !fInjectRx ||
        fIc->ic_state != IEEE80211_S_RUN ||
        fMt7925AmsduLen > sizeof(fMt7925AmsduBuf)) {
        fRxHdrTransDrop++;
        fMt7925AmsduLen = 0;
        return;
    }
    {
        uint8_t *t = fMt7925AmsduBuf;
        memset(t, 0, 26);
        t[0] = 0x88;            /* QoS Data */
        t[1] = 0x02;            /* FromDS, unprotected (HW stripped CCMP) */
        memcpy(t + 4, fIc->ic_myaddr, 6);
        memcpy(t + 10, fIc->ic_bss->ni_bssid, 6);
        memcpy(t + 16, fIc->ic_bss->ni_bssid, 6);
        t[22] = (uint8_t)(fMt7925AmsduSeq & 0xff);
        t[23] = (uint8_t)(fMt7925AmsduSeq >> 8);
        qc = (uint16_t)((fMt7925AmsduQos & 0x000fu) |
                        (fMt7925AmsduQos & 0x0060u) | 0x0080u);
        t[24] = (uint8_t)(qc & 0xff);
        t[25] = (uint8_t)(qc >> 8);
    }
    fRxAmsdu++;
    fRxData++;
    fRxDataRssi = fMt7925AmsduRssi;
    fRxDataLen = fMt7925AmsduLen;
    fRxDataFc = 0x0088u | ((uint32_t)0x02u << 8);
    inj0 = fRxInjected;
    rxInjectNet80211(fMt7925AmsduBuf, fMt7925AmsduLen, fMt7925AmsduChan,
                     (int)fMt7925AmsduRssi, fMt7925AmsduHwdec, NULL);
    if (fRxInjected > inj0)
        fRxDataInjected++;
    fMt7925AmsduLen = 0;
}

int MtkMwx::
mwx7925BssUpdate(struct ieee80211com *ic, struct ieee80211_node *ni,
                 bool active, bool associated, const char *tag)
{
    uint8_t req[MWX7925_BSS_REQ_BASE_BYTES + MWX7925_BSS_MLD_TLV_SIZE +
                MWX7925_BSS_RLM_TLV_SIZE];
    struct Mwx7925BssReqArgs a;
    struct ieee80211_channel *chan = NULL;
    uint32_t st = 0;
    int32_t len;
    int rv;
    uint8_t ch = 0, center = 0, bw = MWX7925_BSS_BW_20MHZ;
    uint8_t band = 2, phymode = 0, nss = 2;
    bool is2g = false;
    char dg[160];

    if (fHwType != MWX_HW_MT7925 || ic == NULL || ni == NULL)
        return EINVAL;
    memset(&a, 0, sizeof(a));
    a.bssIdx = 0;
    a.active = active ? 1 : 0;
    a.omacIdx = 0;
    a.bandIdx = 0xff;
    a.connType = MWX7925_BSS_CONN_TYPE_STA;
    a.connState = associated ? 0 : 1;
    a.wmmIdx = 0;
    if ((ni->ni_bssid[0] | ni->ni_bssid[1] | ni->ni_bssid[2] |
         ni->ni_bssid[3] | ni->ni_bssid[4] | ni->ni_bssid[5]) != 0)
        memcpy(a.bssid, ni->ni_bssid, 6);
    else
        memcpy(a.bssid, ni->ni_macaddr, 6);
    a.bmcTxWlanIdx = (uint16_t)MWX_WTBL_RESERVED;
    a.bcnInterval = ni->ni_intval ? ni->ni_intval : 100;
    a.dtimPeriod = ni->ni_dtimperiod ? ni->ni_dtimperiod : 1;
    a.staIdx = (uint16_t)fTxWcid;
    if (ni->ni_chan != NULL && ni->ni_chan != IEEE80211_CHAN_ANYC &&
        ni->ni_chan->ic_freq != 0) {
        chan = ni->ni_chan;
        ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_freq, chan->ic_flags);
        center = ch;
        if (chan->ic_center_freq1 != 0 &&
            chan->ic_center_freq1 != chan->ic_freq) {
            if (ni->ni_chw == IEEE80211_CHAN_WIDTH_160) {
                center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                     chan->ic_flags);
                bw = MWX7925_BSS_BW_160MHZ;
            } else if (ni->ni_chw == IEEE80211_CHAN_WIDTH_80) {
                center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                     chan->ic_flags);
                bw = MWX7925_BSS_BW_80MHZ;
            } else if (ni->ni_chw == IEEE80211_CHAN_WIDTH_40) {
                center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                     chan->ic_flags);
                bw = MWX7925_BSS_BW_40MHZ;
            }
        }
        is2g = IEEE80211_IS_CHAN_2GHZ(chan);
        band = is2g ? 1 : 2;
        if (is2g) {
            phymode = PHY_MODE_B | PHY_MODE_G;
            if (ieee80211_node_supports_ht(ni))
                phymode |= PHY_MODE_GN;
        } else {
            phymode = PHY_MODE_A;
            if (ieee80211_node_supports_ht(ni))
                phymode |= PHY_MODE_AN;
            if (ieee80211_node_supports_vht(ni))
                phymode |= PHY_MODE_AC;
        }
    }
    nss = (fNicNss >= 1 && fNicNss <= 4) ? (uint8_t)fNicNss : 2;
    a.phymode = phymode;
    a.phymodeExt = 0;
    a.linkIdx = 0;
    a.cipher = (ic->ic_flags & IEEE80211_F_RSNON) ? MWX7925_CIPHER_AES_CCMP :
                                                    MWX7925_CIPHER_NONE;
    a.band = band;
    a.bcFixedRate = 18;
    a.mcFixedRate = 18;
    a.qos = (ni->ni_flags & IEEE80211_NODE_QOS) ? 1 : 0;
    a.slotValid = 1;
    a.slotTime = 9;
    a.includeMld = true;
    a.mldGroupMldId = 0xff;
    a.mldOwnMldId = 32;
    memcpy(a.mldMac, ic->ic_myaddr, 6);
    a.mldRemapIdx = 0xff;
    a.mldLinkId = 0xff;
    if (associated && ch != 0) {
        a.includeRlm = true;
        a.controlChannel = ch;
        a.centerChan = center;
        a.centerChan2 = 0;
        a.bw = bw;
        a.txStreams = nss;
        a.rxStreams = nss;
        a.htOpInfo = (bw != MWX7925_BSS_BW_20MHZ) ? 4 : 0;
    }
    len = mwx7925BssBuildReq(req, sizeof(req), &a);
    if (len < 0)
        return EINVAL;
    rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE, req,
                           (size_t)len, &st);
    snprintf(dg, sizeof(dg),
             "%s bss=%02x%02x%02x ch=%u c=%u bw=%u st=0x%x rv=%d",
             tag ? tag : "?", a.bssid[0], a.bssid[1], a.bssid[2],
             (unsigned)ch, (unsigned)center, (unsigned)bw,
             (unsigned)st, rv);
    hwProp("MtkBss7925", dg);
    XYLog("%s: MT7925 BSS %s\n", __FUNCTION__, dg);
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

/* P10-3b: validate an MT7925 beacon/probe-response at offset o (WTLWireless
 * isBeaconAt): FC 0x80/0x50, non-protected, TA==BSSID unicast, broadcast DA
 * for beacons. */
static bool
mtk7925ScanFrameAt(const uint8_t *p, uint32_t len, uint32_t o)
{
    uint8_t fc;
    if (p == NULL || o + 38u > len)
        return false;
    fc = p[o];
    if ((fc != 0x80u && fc != 0x50u) || p[o + 1] != 0)
        return false;
    if (memcmp(p + o + 10, p + o + 16, 6) != 0 || (p[o + 10] & 1))
        return false;
    if (fc == 0x80u &&
        (p[o + 4] & p[o + 5] & p[o + 6] & p[o + 7] & p[o + 8] & p[o + 9]) != 0xff)
        return false;
    return true;
}

/*
 * P10-3b: MT7925 hw scan request (WTLWireless MtkScan.cpp scanStart():
 * UNI_SCAN_REQ active probe_x2 split-scan dwell 60/120 over US domain
 * channels 1-11 + 36-165; wildcard SSID; broadcast BSSID; specified
 * channels TLV; zero MISC).  Wait for the matching MCU response.
 */
#ifdef AIRPORT_WCL
static bool mtk_wcl_channel_selected(struct ieee80211com *ic, unsigned ch);
#endif

/*
 * P10-4c: generalized MT7925 scan start used by the WCL scan/join path
 * (mcuHwScanChans): honours requested channel lists / fast-scan, the WCL
 * channel bitmap in AIRPORT_WCL builds and per-channel dwell, then falls
 * back to the country domain channel set (P10-4o: FCC 1-11 + 36-165,
 * non-FCC adds 12-13; 5 GHz DFS passive flags are firmware-side).  Mirrors
 * WTLWireless MtkScan.cpp scanStart() UNI_SCAN_REQ layout.
 */
int MtkMwx::
mwx7925ScanStartEx(struct ieee80211com *ic, const uint8_t *chans,
                   const uint8_t *bands, int n, uint16_t dwell)
{
    uint8_t payload[MWX7925_SCAN_BASE_PAYLOAD_BYTES];
    struct Mwx7925ScanReqArgs a;
    struct ieee80211_channel *c;
    uint8_t c2[13], f2[13], c5[25], f5[25], n2 = 0, n5 = 0;
    uint8_t ccSel[2];
    char ccStr[3];
    const char *ccSrc = "default";
    int32_t plen;
    int rv, i;

    if (fHwType != MWX_HW_MT7925 || ic == NULL)
        return EINVAL;
    mwx7925CountrySelect(ccStr, &ccSrc);
    ccSel[0] = (uint8_t)ccStr[0];
    ccSel[1] = (uint8_t)ccStr[1];
    (void)mwx7925PwrDomainChannels(ccSel, c2, f2, c5, f5, &n2, &n5);
    memset(&a, 0, sizeof(a));
    fMt7925ScanSeq = (uint8_t)(((fMt7925ScanSeq) % 0x7f) + 1);
    a.seqNum = (uint8_t)(0x80u | (fMt7925ScanSeq & 0x7fu));
    a.bssIdx = 0;
    a.scanType = 1;              /* active */
    a.probeReqNum = 2;
    a.scanFunc = (uint8_t)MWX7925_SCAN_FUNC_SPLIT_SCAN;
    a.channelMinDwellTime = dwell ? dwell : 60;
    a.channelDwellTime = (a.channelMinDwellTime < 120) ? 120 :
                         a.channelMinDwellTime;
    a.ssidType = 1;              /* wildcard */
    a.ssidsNum = 0;
#ifdef AIRPORT_WCL
    /* P10-4q: mirror Connac2 mcuHwScanChans / itlmt7925 m2Scan: honour
     * WCL active/passive and directed-SSID requests (ssid_type=4,
     * ssids_num=1, len<=32). */
    {
        bool wcl_scan = ic->ic_wcl_scan_requested;
        bool active = !wcl_scan || ic->ic_wcl_scan_active;
        a.scanType = active ? 1 : 0;
        a.probeReqNum = active ? 2 : 0;
        if (wcl_scan && active && ic->ic_wcl_scan_ssid_length > 0 &&
            ic->ic_wcl_scan_ssid_length <= 32) {
            a.ssidType = 0x4;    /* specified SSID (directed probe) */
            a.ssidsNum = 1;
            a.ssids[0].len = (uint8_t)ic->ic_wcl_scan_ssid_length;
            memcpy(a.ssids[0].ssid, ic->ic_wcl_scan_ssid,
                   ic->ic_wcl_scan_ssid_length);
        }
    }
#endif
    memset(a.bssid, 0xff, 6);
    a.channelType = 4;           /* specified channels */

    if (chans != NULL && bands != NULL && n > 0) {
        for (i = 0; i < n && a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; i++) {
            uint8_t ch = chans[i];
            if (ch == 0 || ch > 196)
                continue;
#ifdef AIRPORT_WCL
            if (!mtk_wcl_channel_selected(ic, ch))
                continue;
#endif
            a.channels[a.channelsNum].band = bands[i] ? bands[i] : 2;
            a.channels[a.channelsNum].channelNum = ch;
            a.channelsNum++;
        }
    } else {
        for (c = &ic->ic_channels[1];
             c <= &ic->ic_channels[IEEE80211_CHAN_MAX] &&
             a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; c++) {
            uint8_t ch, band = 0;
            if (c->ic_flags == 0)
                continue;
            ch = (uint8_t)ieee80211_mhz2ieee(c->ic_freq, 0);
            if (ch == 0 || ch > 196)
                continue;
#ifdef AIRPORT_WCL
            if (!mtk_wcl_channel_selected(ic, ch))
                continue;
#endif
            if (!mwx7925PwrChannelAllowed(ccSel, ch, &band))
                continue;
            a.channels[a.channelsNum].band = band;
            a.channels[a.channelsNum].channelNum = ch;
            a.channelsNum++;
        }
        if (a.channelsNum == 0) {
            for (i = 0; i < (int)n2 &&
                        a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; i++) {
                a.channels[a.channelsNum].band = 1;
                a.channels[a.channelsNum].channelNum = c2[i];
                a.channelsNum++;
            }
            for (i = 0; i < (int)n5 &&
                        a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; i++) {
                a.channels[a.channelsNum].band = 2;
                a.channels[a.channelsNum].channelNum = c5[i];
                a.channelsNum++;
            }
        }
    }
    if (a.channelsNum == 0) {
        hwProp("MtkMt7925ScanReq", "unavailable:no-channels");
        return EINVAL;
    }
    plen = mwx7925McuBuildScanReq(payload, sizeof(payload), &a);
    if (plen < 0) {
        hwProp("MtkMt7925ScanReq", "unavailable:build");
        return EINVAL;
    }
    fCurChanValid = false;
    fMt7925ScanDone = false;
    fMt7925ScanActive = true;
    fMt7925ScanRuns++;
    fMt7925ScanStartNs = (uint32_t)mach_absolute_time();
    rv = mcuSendWait(MWX7925_MCU_UNI_CMD_SCAN_REQ, payload, (size_t)plen, NULL);
    if (rv != 0) {
        fMt7925ScanActive = false;
        hwProp("MtkMt7925ScanReq", "unavailable:send");
        return EIO;
    }
    {
        char sg[96];
        snprintf(sg, sizeof(sg),
                 "ok cc=%s src=%s n=%u explicit=%d act=%u ssid=%u",
                 ccStr, ccSrc, (unsigned)a.channelsNum,
                 (chans != NULL && bands != NULL && n > 0) ? 1 : 0,
                 (unsigned)a.scanType, (unsigned)a.ssidsNum);
        hwProp("MtkMt7925ScanReq", sg);
    }
    return 0;
}

int MtkMwx::
mwx7925ScanStart(struct ieee80211com *ic)
{
    uint8_t payload[MWX7925_SCAN_BASE_PAYLOAD_BYTES];
    struct Mwx7925ScanReqArgs a;
    uint8_t c2[13], f2[13], c5[25], f5[25], n2 = 0, n5 = 0;
    uint8_t ccSel[2];
    char ccStr[3];
    const char *ccSrc = "default";
    int32_t plen;
    int rv, i;

    if (fHwType != MWX_HW_MT7925)
        return EINVAL;
    mwx7925CountrySelect(ccStr, &ccSrc);
    ccSel[0] = (uint8_t)ccStr[0];
    ccSel[1] = (uint8_t)ccStr[1];
    (void)mwx7925PwrDomainChannels(ccSel, c2, f2, c5, f5, &n2, &n5);
    memset(&a, 0, sizeof(a));
    fMt7925ScanSeq = (uint8_t)(((fMt7925ScanSeq) % 0x7f) + 1);
    a.seqNum = (uint8_t)(0x80u | (fMt7925ScanSeq & 0x7fu));
    a.bssIdx = 0;
    a.scanType = 1;              /* active */
    a.probeReqNum = 2;
    a.scanFunc = (uint8_t)MWX7925_SCAN_FUNC_SPLIT_SCAN;
    a.channelMinDwellTime = 60;
    a.channelDwellTime = 120;
    a.ssidType = 1;              /* wildcard */
    a.ssidsNum = 0;
    memset(a.bssid, 0xff, 6);
    a.channelType = 4;           /* specified channels */
    for (i = 0; i < (int)n2 && a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; i++) {
        a.channels[a.channelsNum].band = 1;
        a.channels[a.channelsNum].channelNum = c2[i];
        a.channelsNum++;
    }
    for (i = 0; i < (int)n5 && a.channelsNum < MWX7925_SCAN_MAX_CHANNELS; i++) {
        a.channels[a.channelsNum].band = 2;
        a.channels[a.channelsNum].channelNum = c5[i];
        a.channelsNum++;
    }
    plen = mwx7925McuBuildScanReq(payload, sizeof(payload), &a);
    if (plen < 0) {
        hwProp("MtkMt7925ScanReq", "unavailable:build");
        return EINVAL;
    }
    fMt7925ScanDone = false;
    fMt7925ScanActive = true;
    fMt7925ScanRuns++;
    fMt7925ScanStartNs = (uint32_t)mach_absolute_time();
    rv = mcuSendWait(MWX7925_MCU_UNI_CMD_SCAN_REQ, payload, (size_t)plen, NULL);
    if (rv != 0) {
        fMt7925ScanActive = false;
        hwProp("MtkMt7925ScanReq", "unavailable:send");
    } else {
        char sg[80];
        snprintf(sg, sizeof(sg), "ok cc=%s src=%s n=%u (sync)",
                 ccStr, ccSrc, (unsigned)a.channelsNum);
        hwProp("MtkMt7925ScanReq", sg);
    }
    (void)ic;
    return rv;
}

int MtkMwx::
mwx7925ScanCancel()
{
    uint8_t req[12];
    int seq;

    if (fHwType != MWX_HW_MT7925)
        return EINVAL;
    memset(req, 0, sizeof(req));
    req[0] = fMt7925ScanSeq;
    req[1] = 0;                  /* bss_idx */
    mwx7925PutLe16(req + 4, MWX7925_MCU_UNI_SCAN_CANCEL);
    mwx7925PutLe16(req + 6, 8u);
    seq = mcuSendCmdNoWait(MWX7925_MCU_UNI_CMD_SCAN_REQ, req, sizeof(req));
    fMt7925ScanActive = false;
    return seq < 0 ? EIO : 0;
}

/*
 * P10-4b: MT7925 TXS (ptype 0) and TXFREE/TXRX_NOTIFY (ptype 6) parsers.
 * TXS: Linux mt7925_rx_check skips 4 DW header then iterates 12-DW (48B)
 * records; only format <= 1 is accepted for non-MT7928 (Mwx7925Txs.h).
 * TXFREE: Linux mt7925_mac_tx_free / WTLWireless txFree: word0 bits
 * 16..25 = total msdu count, word1 bits 16..19 = version (>=4), data
 * words from offset 8 via Mwx7925TxFree.h.
 */
int MtkMwx::
mwx7925HandleTxs(const uint8_t *buf, uint32_t plen, bool mcuPath)
{
    /* P10-4g: Linux mt7925_rx_check (data/PCIe ring) uses a 4-DW header and
     * 12-DW (48B) records, while mt7925_queue_rx_skb (MCU/skb path) uses a
     * 2-DW header and 8-DW (32B) records; both decode TXS0..7 (32B). */
    uint32_t off = (mcuPath ? MWX7925_TXS_MCU_HDR_DWORDS :
                              MWX7925_TXS_HDR_DWORDS) * 4u;
    uint32_t stride = mcuPath ? MWX7925_TXS_MCU_RECORD_BYTES :
                                MWX7925_TXS_RECORD_BYTES;
    int n = 0;

    if (fHwType != MWX_HW_MT7925 || buf == NULL)
        return 0;
    while (off + stride <= plen) {
        struct Mwx7925TxsInfo ti;
        if (!mwx7925ParseTxs(buf + off, stride, &ti))
            break;
        if (!mwx7925TxsFormatIsPpdu(ti.format) &&
            ti.pid >= MWX7925_TXWI_PKTID_FIRST) {
            fTxsCount++;
            fTxsFixed = ti.fixedRate ? 1u : 0u;
            fTxsBw = ti.bw > 3u ? 3u : ti.bw;
            fTxsRate = ti.txRate;
            fTxsPwr = (uint32_t)(int32_t)(int8_t)ti.txPowerDbm;
            fTxsPid = ti.pid;
            fTxsWcid = ti.wcid;
            if (ti.ackTimeout)
                fTxsAckTo++;
            if (ti.rtsTimeout)
                fTxsRtsTo++;
            if (ti.queueTimeout)
                fTxsQTo++;
            if (ti.baError)
                fTxsBaErr++;
            if (mwx7925TxsHasAckError(ti.raw[0]) || ti.baError)
                fTxsErr++;
            n++;
        }
        off += stride;
    }
    return n;
}

int MtkMwx::
mwx7925HandleTxFree(const uint8_t *buf, uint32_t plen)
{
    uint32_t w0, w1, total, count = 0;
    int freed = 0;

    if (fHwType != MWX_HW_MT7925 || buf == NULL || plen < 8)
        return 0;
    w0 = mwx7925GetLe32(buf);
    w1 = mwx7925GetLe32(buf + 4);
    if (((w1 >> 16) & 0xfu) < 4u) {
        fTxFreeDrop++;
        return 0;
    }
    total = (w0 >> 16) & 0x3ffu;
    fTxFreePkts++;
    if (fTxFreeRawLen == 0) {
        uint32_t rn = plen < sizeof(fTxFreeRaw) ?
                      plen : (uint32_t)sizeof(fTxFreeRaw);
        memcpy(fTxFreeRaw, buf, rn);
        fTxFreeRawLen = plen;
    }
    for (uint32_t o = 8; o + 4 <= plen && count < total; o += 4) {
        struct Mwx7925TxFreeInfo fi;
        uint32_t info = mwx7925GetLe32(buf + o);
        mwx7925ParseTxFree(info, &fi);
        if (fi.pair)
            continue;
        if (fi.header) {
            if (fi.count > 0)
                fTxFreeRetry += (uint32_t)(fi.count - 1u);
            if (fi.stat)
                fTxFreeDrop++;
            continue;
        }
        if (fi.msduId0 != MWX7925_TXF_MSDU_ID_INVALID) {
            count++;
            fTxFreeMsdu++;
            freed++;
        }
        if (fi.msduId1 != MWX7925_TXF_MSDU_ID_INVALID) {
            count++;
            fTxFreeMsdu++;
            freed++;
        }
    }
    return freed;
}

/*
 * P10-4b: common MT7925 RX packet handler (data or MCU ring):
 *   ptype 0 -> TXS, ptype 6 -> TXFREE; frame packets (2/8/7&flag1/sw 0x3801)
 *   parsed via Mwx7925Rxd.h groups and injected into net80211:
 *   beacons/probe responses (BSS scan), other management (AUTH/ASSOC_RESP/
 *   DEAUTH/ACTION), and From-DS DATA (EAPOL counters + data injection).
 * Mirrors WTLWireless MtkNet.cpp rxFrame()/MtkScan.cpp mtkParseFrame() and
 * mt7925-macos m3RxData/m3RxMgmt decision points.
 */
int MtkMwx::
mwx7925HandleRxPacket(const uint8_t *buf, uint32_t plen)
{
    struct Mwx7925RxdGroupInfo gi;
    uint32_t rxd0w, off, flen;
    const uint8_t *fr;
    int rssi_dbm = -60;
    uint8_t chan, ptype, fc0, fc1, ftype, fsub;
    bool isFrame, frameOk;
    const uint8_t *my;

    if (buf == NULL || plen < MWX7925_RXD_BASE_BYTES ||
        plen > MT_RX_DATA_BUF_SIZE)
        return 0;
    rxd0w = mwx7925GetLe32(buf);
    ptype = (uint8_t)((rxd0w >> 27) & 0x1fu);
    if (ptype == 0)
        return mwx7925HandleTxs(buf, plen, false);
    if (ptype == 6)
        return mwx7925HandleTxFree(buf, plen);
    if (!mwx7925ParseRxdGroups(buf, plen, &gi))
        return 0;
    isFrame = (gi.pktType == 2 || gi.pktType == 8 ||
               (gi.pktType == 7 && gi.pktFlag == 1) ||
               ((gi.swPktType & 0x380f) == 0x3801));
    if (!isFrame || gi.fcsErr || gi.icvErr || gi.tkipMicErr ||
        gi.amsduErr || gi.maxLenError ||
        (gi.hdrTrans && gi.cm) ||
        (gi.hdrTransError && !gi.hdrTrans))
        return 0;
    off = gi.headerGap;
    if (off > plen)
        return 0;
    if (gi.hdrTrans) {
        /* P10-4d/4f: firmware/environment translated the frame to 802.3
         * (HDR_TRANS).  payloadFormat==0 is a plain Ethernet MSDU: wrap it
         * in a FromDS 802.11 header with LLC/SNAP.  payloadFormat 3/2/1 are
         * split A-MSDU subframes (first/middle/last): accumulate them into a
         * synthetic QoS A-MSDU frame and inject on the last subframe (or on
         * seq/TID change / 10 ms timeout) for net80211 amsdu_decap. */
        const uint8_t *tf = buf + off;
        uint32_t tflen = plen - off;
        int trssi = -60;
        uint8_t tchan, pfmt;
        uint16_t seqc = 0, qosc = 0;
        uint8_t tid;
        bool qos, tdec;
        const uint8_t *my2;

        fRxHdrTrans++;
        if (tflen < 14u) {
            fRxHdrTransDrop++;
            return 0;
        }
        pfmt = gi.payloadFormat;
        /* P10-4h: HDR_TRANS_ERROR with 802.1Q: Linux mt7925_mac_fill_rx
         * removes the 2-byte length field inserted after the 16-byte VLAN
         * header (pad_start=16; non-VLAN pad_start=0 leaves it untouched).
         * Normalize into fMt7925RxTmp (pfmt!=0 writes AmsduBuf, pfmt==0
         * output was moved to AmsduBuf below, so the input is safe). */
        if (gi.hdrTransError && tflen >= 16u &&
            tf[12] == 0x81u && tf[13] == 0x00u) {
            if (tflen <= 18u || tflen - 2u > sizeof(fMt7925RxTmp)) {
                fRxHdrTransDrop++;
                return 1;
            }
            memcpy(fMt7925RxTmp, tf, 16u);
            memcpy(fMt7925RxTmp + 16u, tf + 18u, tflen - 18u);
            tf = fMt7925RxTmp;
            tflen -= 2u;
        }
        if (gi.hasGroup3) {
            int best = -128;
            int nss = (fNicNss >= 1 && fNicNss <= 4) ? fNicNss : 1;
            for (int ci = 0; ci < nss; ci++) {
                if (gi.rcpi[ci] == 0 || gi.rcpi[ci] == 0xff)
                    continue;
                if (gi.rssi[ci] < 0 && gi.rssi[ci] > best)
                    best = gi.rssi[ci];
            }
            if (best > -128 && best <= 0)
                trssi = best;
        }
        tchan = gi.chFreq;
        if (tchan == 0)
            tchan = (fCurChan > 0 && fCurChan <= IEEE80211_CHAN_MAX) ?
                (uint8_t)fCurChan : 1;
        if (fIc == NULL || fIc->ic_bss == NULL || !fInjectRx ||
            fIc->ic_state != IEEE80211_S_RUN) {
            fRxHdrTransDrop++;
            return 1;
        }
        my2 = fIc->ic_myaddr;
        if (IEEE80211_ADDR_EQ(tf + 6, my2) ||
            (!IEEE80211_IS_MULTICAST(tf) && !IEEE80211_ADDR_EQ(tf, my2))) {
            fRxHdrTransDrop++;
            return 1;
        }
        qos = (gi.hasGroup4 && (gi.frameControl & 0x0080u) != 0);
        if (gi.hasGroup4) {
            seqc = gi.seqCtrl;
            qosc = gi.qosCtrl;
        }
        tid = (uint8_t)(qosc & 0x000fu);
        tdec = mwx7925RxdDecrypted(&gi);
        /* P10-4w: on an RSN link only hardware-decrypted CCMP translated
         * frames are taken (Linux/WTL rxTranslated policy). */
        if (!mwx7925RxdHdrTransSecOk(&gi,
                (fIc->ic_flags & IEEE80211_F_RSNON) != 0)) {
            fRxHdrTransDrop++;
            return 1;
        }
        if (pfmt != 0) {
            uint32_t payloadLen = tflen - 14u;
            uint32_t subLen = 14u + 8u + payloadLen;
            uint32_t padded = (subLen + 3u) & ~3u;
            uint8_t *p;
            if (!qos || !gi.hasGroup4 || payloadLen > 2304u) {
                fRxHdrTransDrop++;
                return 1;
            }
            if (fMt7925AmsduActive &&
                (pfmt == 3u || fMt7925AmsduSeq != seqc ||
                 (fMt7925AmsduQos & 0x000fu) != tid ||
                 fMt7925AmsduHwdec != tdec))
                mwx7925FlushTransAmsdu();
            if (!fMt7925AmsduActive) {
                fMt7925AmsduActive = true;
                fMt7925AmsduLen = 26u;
                fMt7925AmsduSeq = seqc;
                fMt7925AmsduQos = qosc;
                fMt7925AmsduChan = tchan;
                fMt7925AmsduRssi = (int8_t)trssi;
                fMt7925AmsduHwdec = tdec;
                fMt7925AmsduTick = mach_absolute_time();
            }
            if (fMt7925AmsduLen + padded > sizeof(fMt7925AmsduBuf)) {
                mwx7925FlushTransAmsdu();
                fRxHdrTransDrop++;
                return 1;
            }
            p = fMt7925AmsduBuf + fMt7925AmsduLen;
            memcpy(p, tf, 12);      /* DA + SA */
            p[12] = (uint8_t)((8u + payloadLen) >> 8);
            p[13] = (uint8_t)((8u + payloadLen) & 0xff);
            p[14] = 0xaa; p[15] = 0xaa; p[16] = 0x03;
            p[17] = 0; p[18] = 0; p[19] = 0;
            p[20] = tf[12]; p[21] = tf[13];
            memcpy(p + 22, tf + 14, payloadLen);
            memset(p + subLen, 0, padded - subLen);
            fMt7925AmsduLen += (pfmt == 1u) ? subLen : padded;
            if (pfmt == 1u)
                mwx7925FlushTransAmsdu();
            return 1;
        }
        if (fMt7925AmsduActive)
            mwx7925FlushTransAmsdu();
        {
            uint8_t *t;
            uint32_t hl, total;
            hl = qos ? 26u : 24u;
            total = hl + 8u + (tflen - 14u);
            if (total > sizeof(fMt7925AmsduBuf)) {
                fRxHdrTransDrop++;
                return 1;
            }
            t = fMt7925AmsduBuf;
            memset(t, 0, hl);
            t[0] = qos ? 0x88 : 0x08;
            t[1] = 0x02;        /* From DS; HW stripped CCMP */
            memcpy(t + 4, tf, 6);
            memcpy(t + 10, fIc->ic_bss->ni_bssid, 6);
            memcpy(t + 16, tf + 6, 6);
            t[22] = (uint8_t)(seqc & 0xff);
            t[23] = (uint8_t)(seqc >> 8);
            if (qos) {
                uint16_t qc = (uint16_t)((qosc & 0x000fu) |
                                         (qosc & 0x0060u));
                t[24] = (uint8_t)(qc & 0xff);
                t[25] = (uint8_t)(qc >> 8);
            }
            t[hl + 0] = 0xaa; t[hl + 1] = 0xaa; t[hl + 2] = 0x03;
            t[hl + 3] = 0; t[hl + 4] = 0; t[hl + 5] = 0;
            t[hl + 6] = tf[12]; t[hl + 7] = tf[13];
            memcpy(t + hl + 8, tf + 14, tflen - 14);
            {
                uint32_t inj0 = fRxInjected;
                fRxData++;
                fRxDataRssi = trssi;
                fRxDataLen = total;
                fRxDataFc = (uint32_t)t[0] | ((uint32_t)t[1] << 8);
                rxInjectNet80211(t, total, tchan, trssi, tdec, NULL);
                if (fRxInjected > inj0)
                    fRxDataInjected++;
            }
        }
        return 1;
    }
    if (off + 16u > plen)
        return 0;
    fr = buf + off;
    flen = plen - off;
    fc0 = fr[0];
    fc1 = fr[1];
    ftype = fc0 & 0x0cu;
    fsub = fc0 & 0xf0u;
    if (ftype == 0x04) {
        /* P10-4h: control frames -> net80211 ieee80211_recv_bar() for RX
         * BlockAck window sliding.  BAR is 20 bytes (addr1=RA, addr2=TA);
         * rxInjectNet80211 requires >= sizeof(ieee80211_frame)=24, so pad a
         * copy in scratch to 24 after validating RA == our MAC. */
        int crssi = -60;
        uint8_t cchan;
        uint32_t blen;
        if (fsub != IEEE80211_FC0_SUBTYPE_BAR || flen < 20u ||
            flen > sizeof(fMt7925RxTmp))
            return 0;
        if (fIc == NULL || !fInjectRx ||
            fIc->ic_state != IEEE80211_S_RUN ||
            !IEEE80211_ADDR_EQ(fr + 4, fIc->ic_myaddr))
            return 0;
        if (gi.hasGroup3) {
            int best = -128;
            int nss = (fNicNss >= 1 && fNicNss <= 4) ? fNicNss : 1;
            for (int ci = 0; ci < nss; ci++) {
                if (gi.rcpi[ci] == 0 || gi.rcpi[ci] == 0xff)
                    continue;
                if (gi.rssi[ci] < 0 && gi.rssi[ci] > best)
                    best = gi.rssi[ci];
            }
            if (best > -128 && best <= 0)
                crssi = best;
        }
        cchan = gi.chFreq;
        if (cchan == 0)
            cchan = (fCurChan > 0 && fCurChan <= IEEE80211_CHAN_MAX) ?
                (uint8_t)fCurChan : 1;
        memcpy(fMt7925RxTmp, fr, flen);
        blen = flen;
        if (blen < sizeof(struct ieee80211_frame)) {
            memset(fMt7925RxTmp + blen, 0,
                   sizeof(struct ieee80211_frame) - blen);
            blen = (uint32_t)sizeof(struct ieee80211_frame);
        }
        fRxCtlBar++;
        rxInjectNet80211(fMt7925RxTmp, blen, cchan, crssi, false, NULL);
        return 1;
    }
    if (flen < 24u)
        return 0;
    my = fIc != NULL ? fIc->ic_myaddr : NULL;
    frameOk = ((fc0 & 3u) == 0);
    if (frameOk) {
        if (ftype == 0) {
            if (fsub == 0x80 || fsub == 0x50)
                frameOk = mtk7925ScanFrameAt(buf, plen, off);
            else
                frameOk = (my != NULL &&
                           (IEEE80211_ADDR_EQ(fr + 4, my) ||
                            IEEE80211_IS_MULTICAST(fr + 4)));
        } else if (ftype == 0x08) {
            frameOk = ((fc1 & 3u) == 2);    /* From DS */
            if (frameOk && my != NULL)
                frameOk = (IEEE80211_IS_MULTICAST(fr + 4) ||
                           IEEE80211_ADDR_EQ(fr + 4, my));
        } else {
            frameOk = false;
        }
    }
    if (!frameOk) {
        bool found = false;
        for (uint32_t o = 32; o + 24u <= plen && o < 240u; o++) {
            uint8_t f0 = buf[o], f1 = buf[o + 1];
            if ((f0 & 3u) != 0)
                continue;
            uint8_t t = f0 & 0x0cu, st = f0 & 0xf0u;
            if (t == 0 && (st == 0x80 || st == 0x50) &&
                mtk7925ScanFrameAt(buf, plen, o)) {
                off = o;
                found = true;
                break;
            }
            if (t == 0 && my != NULL &&
                (IEEE80211_ADDR_EQ(buf + o + 4, my) ||
                 IEEE80211_IS_MULTICAST(buf + o + 4)) &&
                (st == 0xb0 || st == 0x10 || st == 0xc0 ||
                 st == 0xa0 || st == 0xd0)) {
                off = o;
                found = true;
                break;
            }
            if (t == 0x08 && (f1 & 3u) == 2 && my != NULL &&
                (IEEE80211_IS_MULTICAST(buf + o + 4) ||
                 IEEE80211_ADDR_EQ(buf + o + 4, my))) {
                off = o;
                found = true;
                break;
            }
        }
        if (!found) {
            fRxOtherKinds++;
            return 0;
        }
        fr = buf + off;
        flen = plen - off;
        fc0 = fr[0];
        fc1 = fr[1];
        ftype = fc0 & 0x0cu;
        fsub = fc0 & 0xf0u;
    }
    if (gi.hasGroup3) {
        int best = -128;
        int nss = (fNicNss >= 1 && fNicNss <= 4) ? fNicNss : 1;
        for (int ci = 0; ci < nss; ci++) {
            if (gi.rcpi[ci] == 0 || gi.rcpi[ci] == 0xff)
                continue;
            if (gi.rssi[ci] < 0 && gi.rssi[ci] > best)
                best = gi.rssi[ci];
        }
        if (best > -128 && best <= 0)
            rssi_dbm = best;
    }
    chan = gi.chFreq;
    if (chan == 0 && ftype == 0 && (fsub == 0x80 || fsub == 0x50) && flen >= 36) {
        uint32_t p = 36;
        while (p + 2 <= flen && p + 2 + fr[p + 1] <= flen) {
            uint8_t tag = fr[p], tlen = fr[p + 1];
            if ((tag == 3 || tag == 61) && tlen >= 1) {
                chan = fr[p + 2];
                break;
            }
            p += 2 + tlen;
        }
    }
    if (chan == 0)
        chan = (fCurChan > 0 && fCurChan <= IEEE80211_CHAN_MAX) ?
               (uint8_t)fCurChan : 1;
    fRxFrameOff = off;
    fRxFrameLen = flen;
    fRxFrameRssi = rssi_dbm;
    fRxFrameChfreq = chan;

    if (ftype == 0 && (fsub == 0x80 || fsub == 0x50)) {
        fRxFrames++;
        fMt7925ScanRxFrames++;
        if (fsub == 0x80) {
            fRxBeacons++;
            fMt7925ScanBcn++;
        } else {
            fRxProbeResp++;
            fMt7925ScanProbe++;
        }
        if (fIc != NULL) {
            uint32_t inj0 = fRxInjected, fail0 = fRxInjectFail;
            rememberBssChan(fr + 10, chan);
            if (fInjectRx)
                rxInjectNet80211(fr, flen, chan, rssi_dbm, false, NULL);
            if (fRxInjected > inj0)
                fMt7925ScanInjected++;
            if (fRxInjectFail > fail0)
                fMt7925ScanInjectFail++;
        }
        return 1;
    }
    if (ftype == 0) {
        /* Other management: AUTH / ASSOC_RESP / DEAUTH / DISASSOC / ACTION */
        fRxFrames++;
        if (fsub == 0xb0) {
            fRxAuthResp++;
        } else if (fsub == 0x10) {
            fRxAssocResp++;
            if (flen >= sizeof(fRxAssocSnap)) {
                fRxAssocSnapLen = (uint32_t)sizeof(fRxAssocSnap);
                memcpy(fRxAssocSnap, fr, sizeof(fRxAssocSnap));
            } else if (flen > 0) {
                fRxAssocSnapLen = flen;
                memcpy(fRxAssocSnap, fr, flen);
            }
        } else if (fsub == 0xd0) {
            fRxAction++;
            fActCount++;
            fActLen = flen;
            uint32_t an = flen < sizeof(fActBuf) ?
                          flen : (uint32_t)sizeof(fActBuf);
            if (fr[1] & IEEE80211_FC1_PROTECTED)
                memset(fActBuf, 0, sizeof(fActBuf));
            else
                memcpy(fActBuf, fr, an);
        } else {
            fRxOtherKinds++;
        }
        if (fIc != NULL) {
            uint32_t inj0 = fRxInjected, fail0 = fRxInjectFail;
            if (fInjectRx &&
                (fsub == 0xd0 || fIc->ic_state >= IEEE80211_S_AUTH))
                rxInjectNet80211(fr, flen, chan, rssi_dbm, false, NULL);
            if (fRxInjected > inj0)
                fMt7925ScanInjected++;
            if (fRxInjectFail > fail0)
                fMt7925ScanInjectFail++;
        }
        return 1;
    }
    if (ftype == 0x08) {
        bool prot = (fc1 & IEEE80211_FC1_PROTECTED) != 0;
        bool qos = (fc0 & 0x80u) != 0;
        bool amsduBit = qos && flen >= 26 && (fr[24] & 0x80u) != 0;
        bool fmtPad = gi.payloadFormat != 0;
        fRxFrames++;
        fRxData++;
        fRxDataRssi = rssi_dbm;
        fRxDataLen = flen;
        fRxDataFc = (uint32_t)fc0 | ((uint32_t)fc1 << 8);
        if (prot) {
            fRxProt++;
        } else if (flen >= 24) {
            uint32_t hl = ieee80211_get_hdrlen(
                (const struct ieee80211_frame *)fr);
            if (hl >= 24 && hl + 15 <= flen) {
                int kind = mtk_eapol_kind(fr + hl, flen - hl);
                if (kind > 0) {
                    fRxEapol++;
                    if (kind <= 4)
                        fRxEapolKind[kind - 1]++;
                    noteEvent("EAPOL rx k%u len=%u st=%u",
                              (unsigned)kind,
                              (unsigned)(flen - hl),
                              fIc != NULL ? (unsigned)fIc->ic_state : 9u);
                }
            }
        }
        if (amsduBit || fmtPad)
            fRxAmsdu++;
        if (fIc != NULL) {
            bool hwdec = mwx7925RxdDecrypted(&gi);
            uint32_t inj0 = fRxInjected, fail0 = fRxInjectFail;
            if (fInjectRx && fIc->ic_state == IEEE80211_S_RUN) {
                if (fmtPad) {
                    /* Hardware split A-MSDU frame: remove the 2-byte pad
                     * after the MAC header (Linux mt7921_mac_fill_rx /
                     * MT7922 RX path) before net80211 amsdu_decap. */
                    uint32_t hl = ieee80211_get_hdrlen(
                        (const struct ieee80211_frame *)fr);
                    if (flen >= 26u && hl + 2u <= flen &&
                        flen - 2u <= sizeof(fMt7925RxTmp)) {
                        memcpy(fMt7925RxTmp, fr, hl);
                        memcpy(fMt7925RxTmp + hl, fr + hl + 2u,
                               flen - hl - 2u);
                        rxInjectNet80211(fMt7925RxTmp, flen - 2u, chan,
                                         rssi_dbm, hwdec && prot, NULL);
                    } else {
                        fRxInjectFail++;
                    }
                } else if (flen <= sizeof(fMt7925RxTmp)) {
                    rxInjectNet80211(fr, flen, chan, rssi_dbm,
                                     hwdec && prot, NULL);
                } else {
                    fRxInjectFail++;
                }
            }
            if (fRxInjected > inj0)
                fRxDataInjected++;
            if (fRxInjectFail > fail0)
                (void)fail0;
        }
        return 1;
    }
    return 0;
}

/*
 * P10-3b: drain the MT7925 RX data ring and inject beacon/probe-response
 * frames into net80211 (scan-only phase).  Mirrors WTLWireless
 * MtkScan.cpp pollRx()/mtkParseFrame()/rxRssi() using Mwx7925Rxd.h:
 * RXD base 32B + groups (G4/G1/G2/G3/P-RXV [+G5]) + removePad gap,
 * pkt type reclassification (NORMAL=2, NORMAL_MCU=8, SW FRAME 0x3801),
 * RSSI from P-RXV RCPI via (rcpi-220)/2, channel from RXD3 CH_FREQ or IE.
 */
int MtkMwx::
mwx7925PollRxScan()
{
    struct mtk_mwx_desc *d = (struct mtk_mwx_desc *)fDmaRx.desc.vaddr;
    int n = 0;

    if (fHwType != MWX_HW_MT7925 || d == NULL || fRxSlots == NULL ||
        fDmaRx.count == 0)
        return 0;
    for (;;) {
        uint32_t raw = regRead(fDmaRx.regbase + MT_DMA_DMA_IDX);
        uint32_t last, idx, ctrl, plen;
        uint8_t *buf;

        if (raw == 0xffffffffU) {
            fRxBusErr++;
            break;
        }
        fRxRawDmaIdx = raw;
        last = raw % fDmaRx.count;
        idx = fDmaRx.cons;
        ctrl = le32toh(d[idx].ctrl);
        fRxLastCtrl = ctrl;
        {
            bool ddone = (ctrl & MT_DMA_CTL_DMA_DONE) != 0;
            if (ddone) {
                if (fRxDmaDoneSeen == 0)
                    fRxDmaDoneSeen = 1;
                if (idx == last)
                    fRxDmaDoneOnly++;
            } else {
                if (idx == last)
                    break;
                if (fRxDmaDoneSeen != 0)
                    break;
                fRxIdxMismatch++;
            }
        }
        plen = (ctrl >> MT_DMA_CTL_SD_LEN0_SHIFT) & MT_DMA_CTL_SD_LEN_MASK;
        if (fRxSlots[idx].vaddr == NULL)
            break;
        buf = (uint8_t *)fRxSlots[idx].vaddr;

        /* Release the ring entry before injecting (see mcuPollRing). */
        {
            uint32_t p = fDmaRx.prod;
            d[p].buf0 = (uint32_t)fRxSlots[p].paddr;
            d[p].buf1 = 0;
            d[p].info = 0;
            d[p].ctrl = htole32(mtk_rx_desc_ctrl(fHwType,
                                                 MT_RX_DATA_BUF_SIZE));
            __sync_synchronize();
            fDmaRx.prod = (p + 1) % fDmaRx.count;
            regWrite(fDmaRx.regbase + MT_DMA_CPU_IDX, fDmaRx.prod);
        }
        fDmaRx.cons = (idx + 1) % fDmaRx.count;
        n++;
        if (plen < MWX7925_RXD_BASE_BYTES || plen > MT_RX_DATA_BUF_SIZE)
            continue;
        if (plen > fRxMaxLen)
            fRxMaxLen = plen;
        (void)mwx7925HandleRxPacket(buf, plen);
    }
    return n;
}

/*
 * P10-3b: synchronous MT7925 scan test for bring-up/validation (called at
 * attach when preinit succeeded; analogous to MT7922 mwxScanTest).  Forces
 * net80211 SCAN state, starts hw scan, polls MCU + data ring up to ~3.5 s,
 * injects beacon/probe results and publishes MtkMt7925Scan and MtkScanNodes properties.
 */
int MtkMwx::
mwx7925ScanTest(struct ieee80211com *ic, bool leaveScan)
{
    int rv;
    bool oldInject;
    enum ieee80211_state oldState;
    int t;
    char list[200];
    int nscan = 0, li = 0;
    struct ieee80211_node *ni;

    if (fHwType != MWX_HW_MT7925 || ic == NULL)
        return EINVAL;
    oldInject = fInjectRx;
    oldState = ic->ic_state;
    fIc = ic;
    ic->ic_state = IEEE80211_S_SCAN;
    fInjectRx = true;
    fRxFrames = fRxBeacons = fRxProbeResp = fRxOtherKinds = 0;
    fRxInjected = fRxInjectFail = 0;
    fMt7925ScanRxFrames = fMt7925ScanBcn = fMt7925ScanProbe = 0;
    fMt7925ScanInjected = fMt7925ScanInjectFail = 0;
    fMt7925ScanDone = false;
    rv = mwx7925ScanStart(ic);
    if (rv == 0) {
        for (t = 0; t < 1750; t++) {
            (void)mcuPollRx();
            (void)mwx7925PollRxScan();
            pollIrqAck();
            if (fMt7925ScanDone)
                break;
            IODelay(2000);
        }
        if (!fMt7925ScanDone) {
            fMt7925ScanTimeouts++;
            (void)mwx7925ScanCancel();
        } else {
            fMt7925ScanDones++;
        }
        fMt7925ScanActive = false;
    }
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (ni->ni_esslen == 0 || ni->ni_chan == NULL)
            continue;
        nscan++;
        if (nscan <= 4 && li < (int)sizeof(list) - 48) {
            char s2[33];
            int j, k = ni->ni_esslen > 32 ? 32 : ni->ni_esslen;
            for (j = 0; j < k; j++) {
                uint8_t c = ni->ni_essid[j];
                s2[j] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
            }
            s2[k] = '\0';
            li += snprintf(list + li, sizeof(list) - (size_t)li,
                           "%s%s(ch%u,rssi=%d)", li ? " | " : "", s2,
                           (unsigned)ieee80211_chan2ieee(ic, ni->ni_chan),
                           (int)ni->ni_rssi + MTK_MIN_DBM);
        }
    }
    {
        char dg[240];
        snprintf(dg, sizeof(dg),
                 "runs=%u done=%u timeout=%u bcn=%u probe=%u rx=%u inj=%u fail=%u beacons=%u seq=%u",
                 (unsigned)fMt7925ScanRuns, (unsigned)fMt7925ScanDones,
                 (unsigned)fMt7925ScanTimeouts, (unsigned)fMt7925ScanBcn,
                 (unsigned)fMt7925ScanProbe, (unsigned)fMt7925ScanRxFrames,
                 (unsigned)fMt7925ScanInjected, (unsigned)fMt7925ScanInjectFail,
                 (unsigned)fMt7925ScanBeacons, (unsigned)fMt7925ScanSeqDone);
        hwProp("MtkMt7925Scan", dg);
    }
    hwProp("MtkHwScan", rv == 0 ? "ok" : "unavailable:send");
    hwProp("MtkScanDone", fMt7925ScanDone ? "ok (mt7925)" : "unavailable:timeout");
    hwProp("MtkScanNodes", nscan ? list : "none");
    reportRxTxProps();
    fInjectRx = oldInject;
    if (!leaveScan)
        ic->ic_state = oldState;
    XYLog("%s: mt7925 scan rv=%d done=%d rx=%u bcn=%u probe=%u inj=%u nodes=%d\n",
          __FUNCTION__, rv, fMt7925ScanDone ? 1 : 0,
          (unsigned)fMt7925ScanRxFrames, (unsigned)fMt7925ScanBcn,
          (unsigned)fMt7925ScanProbe, (unsigned)fMt7925ScanInjected, nscan);
    return rv;
}

/*
 * P3 pre-init, following OpenBSD mwx_preinit()/mwx_init():
 *   mwx_mcu_set_deep_sleep(ena): CE CHIP_CONFIG (0x000400ca) with
 *     struct mwx_connac_config { id, type, resp_type, data_size, resv,
 *     data[320] } where data = "KeepFullPwr <!ena>" (fire-and-forget).
 *   mt7921_mcu_set_mac_enable(band, enable): ext MAC_INIT_CTRL (0x000046ed),
 *     payload {enable, band, 0, 0}, waits for ack.
 *   mt7921_mcu_set_channel_domain(): CE SET_CHAN_DOMAIN (0x0004000f),
 *     payload = 12-byte header {alpha2[4], bw_2g=0, bw_5g=3, bw_6g=3, pad,
 *     n_2ch, n_5ch, n_6ch, pad2} followed by n * {le16 hw_value, u16 pad,
 *     le32 flags}; fire-and-forget like OpenBSD mwx_mcu_send_mbuf(seqp=NULL).
 */
struct mtk_connac_config {
    uint16_t id;
    uint8_t type;
    uint8_t resp_type;
    uint16_t data_size;
    uint16_t resv;
    uint8_t data[320];
} __attribute__((packed));

/* Read the low 32 bits of the hardware TSF (microseconds) via LPON UTTR. */
uint32_t MtkMwx::
readTsfLo()
{
    /* Linux mt792x_get_tsf(): set MT_LPON_TCR(0,0) SW_MODE (bits 1:0 = 3)
     * then read MT_LPON_UTTR0/UTTR1.  Toggle SW_MODE 0->3 first so the
     * software-read latch triggers on every call (writing the same value
     * twice may not re-latch; that left the old implementation frozen). */
    uint32_t lo;
    regWrite(0x820eb0a8U, 0U);
    regWrite(0x820eb0a8U, 3U);
    lo = regRead(0x820eb080U);   /* MT_LPON_UTTR0(0) */
    (void)regRead(0x820eb084U);  /* MT_LPON_UTTR1(0) */
    return lo;
}

int MtkMwx::
mcuSetDeepSleep(int ena)
{
    struct mtk_connac_config cfg;
    int seq;

    if (fHwType == MWX_HW_MT7925) {
        uint8_t req[MWX7925_CFG_CHIP_CONFIG_REQ_SIZE];
        int seq;
        if (!mwx7925CfgBuildDeepSleep(req, sizeof(req), ena != 0))
            return EINVAL;
        /* UNI CHIP_CONFIG clears the ACK bit (fire-and-forget), so do not
         * wait for a response that never arrives. */
        seq = mcuSendCmdNoWait(MWX7925_MCU_UNI_CMD_CHIP_CONFIG, req,
                               sizeof(req));
        return seq < 0 ? EIO : 0;
    }
    memset(&cfg, 0, sizeof(cfg));
    snprintf((char *)cfg.data, sizeof(cfg.data), "KeepFullPwr %d", !ena);
    seq = mcuSendCmd(MCU_CE_CMD_CHIP_CONFIG, &cfg, sizeof(cfg));
    return seq < 0 ? EIO : 0;
}

/* Set station power-save profile: 0 = awake, 1 = static PS, 2 = dynamic PS
 * (Linux mt76_connac_mcu_set_vif_ps via MCU_CE_CMD_SET_PS_PROFILE, no wait). */
int MtkMwx::
mcuSetPsProfile(uint8_t ps_state)
{
    if (fHwType == MWX_HW_MT7925) {
        /* Connac2 MCU_CE_CMD_SET_PS_PROFILE has no MT7925 equivalent in the
         * reference paths; keep the station awake. */
        (void)ps_state;
        return 0;
    }
    uint8_t req[2] = { 0 /* bss_idx */, ps_state };
    int seq = mcuSendCmd(MCU_CE_CMD_SET_PS_PROFILE, req, sizeof(req));
    return seq < 0 ? EIO : 0;
}

/* P5 sleep/wake: Linux mt76_connac_mcu_set_hif_suspend() /
 * OpenBSD mwx_mcu_set_hif_suspend(): MCU_UNI_CMD_HIF_CTRL with
 * hif_type=2 (HIF_PCIE) + UNI_HIF_CTRL_BASIC TLV {suspend}. */
int MtkMwx::
mcuSetHifSuspend(int suspend, int timeoutMs)
{
    struct {
        uint8_t hif_type;
        uint8_t pad[3];
        struct {
            uint16_t tag, len;
            uint8_t suspend;
            uint8_t pad7[7];
        } __attribute__((packed)) hif_suspend;
    } __attribute__((packed)) req;
    uint32_t st = 0;
    int rv;

    memset(&req, 0, sizeof(req));
    req.hif_type = 2;   /* HIF_PCIE */
    req.hif_suspend.tag = htole16(UNI_HIF_CTRL_BASIC);
    req.hif_suspend.len = htole16((uint16_t)sizeof(req.hif_suspend));
    req.hif_suspend.suspend = (uint8_t)(suspend ? 1 : 0);
    if (fHwType == MWX_HW_MT7925) {
        /* P10-4e: Connac3 HIF_CTRL clears the ACK bit (Linux
         * mt76_connac_mcu_set_hif_suspend(..., wait_resp=false)); send
         * fire-and-forget instead of waiting for a response. */
        int seq = mcuSendCmdNoWait(MWX7925_MCU_UNI_CMD_HIF_CTRL, &req,
                                   sizeof(req));
        (void)st; (void)timeoutMs;
        return seq < 0 ? EIO : 0;
    }
    rv = mcuSendWaitStatusT(MCU_UNI_CMD_HIF_CTRL, &req, sizeof(req), &st, timeoutMs);
    if (rv != 0)
        return rv;
    return st != 0 ? EIO : 0;
}

int MtkMwx::
mcuSetMacEnable(int band, int enable)
{
    if (fHwType == MWX_HW_MT7925) {
        /* Connac3 has no MCU_EXT_CMD_MAC_INIT_CTRL equivalent in the MT7925
         * reference paths (OpenBSD skips set_mac_enable on MT7925; WTL does
         * not use it); keep a no-op so callers cannot send a Connac2 command. */
        (void)band; (void)enable;
        return 0;
    }
    uint8_t req[4] = { (uint8_t)enable, (uint8_t)band, 0, 0 };
    return mcuSendWait(MCU_EXT_CMD_MAC_INIT_CTRL, req, sizeof(req), NULL);
}

/*
 * Linux mt7921_mac_init() calls mt76_connac_mcu_set_rts_thresh(dev, 0x92b, 0):
 * MCU_EXT_CMD(PROTECT_CTRL) with prot_idx=1, band=0, len_thresh=2347,
 * pkt_thresh=2.  Without this command the firmware leaves AGG PCR1 at its
 * reset value 0x1 (RTS0_NUM_THRES=0 / RTS0_LEN_THRES=1), which makes the
 * MAC wait ~2.3 ms per PPDU (TXS tx_delay ~74 units) before transmitting.
 * Programming PCR1 to (2<<23)|0x92b drops tx_delay to ~3-4 units and ping
 * RTT from ~5.0 ms to ~2.7 ms (verified 2026-12-24).  hwMacInit() also
 * writes PCR1 directly as a fallback if the MCU command is unavailable.
 */
int MtkMwx::
mcuSetRtsThreshold(uint32_t len_thresh, uint32_t pkt_thresh)
{
    if (fHwType == MWX_HW_MT7925) {
        uint8_t rreq[MWX7925_CFG_RTS_REQ_SIZE];
        (void)pkt_thresh;   /* MT7925 BAND_CONFIG RTS TLV fixes pkt_thresh=2 */
        if (!mwx7925CfgBuildRtsThresh(rreq, sizeof(rreq), 0, len_thresh))
            return EINVAL;
        return mcuSendWait(MWX7925_MCU_UNI_CMD_BAND_CONFIG, rreq,
                           sizeof(rreq), NULL);
    }
    struct {
        uint8_t prot_idx;
        uint8_t band;
        uint8_t rsv[2];
        uint32_t len_thresh;
        uint32_t pkt_thresh;
    } __attribute__((packed)) req;

    memset(&req, 0, sizeof(req));
    req.prot_idx = 1;
    req.band = 0;   /* Linux band 0 = active hardware BN0 (0x820e....) */
    req.len_thresh = htole32(len_thresh);
    req.pkt_thresh = htole32(pkt_thresh);
    return mcuSendWait(MCU_EXT_CMD_PROTECT_CTRL, &req, sizeof(req), NULL);
}

/*
 * Re-assert AGG PCR1 after any initialization/association step that may
 * reset the MAC protection registers (mcuSetMacEnable / CHANNEL_SWITCH /
 * STA_REC_UPDATE etc.).  Without this the register falls back to 0x1 after
 * boot even though hwMacInit() programmed 0x0100092b.
 */
void MtkMwx::
macApplyRtsThresh(const char *where)
{
    uint32_t b0r, b1r;
    char dg[128];

    regWrite(MT_AGG_PCR0(1, 1), MT_AGG_PCR1_RTS_OFF_VAL);
    regWrite(MT_AGG_PCR0(0, 1), MT_AGG_PCR1_RTS_OFF_VAL);
    b0r = regRead(MT_AGG_PCR0(0, 1));
    b1r = regRead(MT_AGG_PCR0(1, 1));
    snprintf(dg, sizeof(dg), "%s b0=%08x b1=%08x fixes=%u",
             where != NULL ? where : "?", (unsigned)b0r, (unsigned)b1r,
             (unsigned)fRtsFixCount);
    hwProp("MtkRtsThresh", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
}

int MtkMwx::
mcuSetChannelDomain(struct ieee80211com *ic)
{
    uint8_t buf[12 + 64 * 8];
    uint8_t *p, *end;
    int i, n2 = 0, n5 = 0, seq;

    if (ic == NULL)
        return EINVAL;
    if (fHwType == MWX_HW_MT7925) {
        uint8_t dom[16 + 40 * 8];
        struct Mwx7925ChanDomainArgs da;
        struct Mwx7925ChanDomainChan ch2[11], ch5[25];
        static const uint8_t kCh2[11] = { 1,2,3,4,5,6,7,8,9,10,11 };
        static const uint8_t kCh5[25] = {
            36,40,44,48,52,56,60,64,100,104,108,112,116,
            120,124,128,132,136,140,144,149,153,157,161,165
        };
        int32_t dlen;
        memset(ch2, 0, sizeof(ch2));
        memset(ch5, 0, sizeof(ch5));
        for (int ci = 0; ci < 11; ci++) ch2[ci].hwValue = kCh2[ci];
        for (int ci = 0; ci < 25; ci++) {
            ch5[ci].hwValue = kCh5[ci];
            ch5[ci].flags = (kCh5[ci] >= 52 && kCh5[ci] <= 144) ? 0x0au : 0u;
        }
        memset(&da, 0, sizeof(da));
        da.alpha2[0] = 'U'; da.alpha2[1] = 'S';
        da.bw2g = 0; da.bw5g = 3; da.bw6g = 3;
        da.count2g = 11; da.count5g = 25; da.count6g = 0;
        da.ch2g = ch2; da.ch5g = ch5; da.ch6g = NULL;
        dlen = mwx7925ChanDomainBuild(dom, sizeof(dom), &da);
        if (dlen < 0)
            return EINVAL;
        return mcuSendWait(MWX7925_MCU_UNI_CMD_SET_DOMAIN_INFO, dom,
                           (size_t)dlen, NULL);
    }
    memset(buf, 0, sizeof(buf));
    buf[0] = '0';   /* alpha2 "00" (OpenBSD sc_alpha2) */
    buf[1] = '0';
    buf[4] = 0;     /* bw_2g: BW_20_40M */
    buf[5] = 3;     /* bw_5g: BW_20_40_80_160M */
    buf[6] = 3;     /* bw_6g: BW_20_40_80_160M */
    p = buf + 12;
    end = buf + sizeof(buf);
    for (i = 1; i <= IEEE80211_CHAN_MAX && p + 8 <= end; i++) {
        struct ieee80211_channel *chan = &ic->ic_channels[i];
        uint16_t hv;
        uint32_t fl;

        if (chan->ic_flags == 0)
            continue;
        hv = (uint16_t)i;
        fl = (uint32_t)chan->ic_flags;
        p[0] = (uint8_t)(hv & 0xff);
        p[1] = (uint8_t)(hv >> 8);
        p[2] = 0;
        p[3] = 0;
        p[4] = (uint8_t)(fl & 0xff);
        p[5] = (uint8_t)((fl >> 8) & 0xff);
        p[6] = (uint8_t)((fl >> 16) & 0xff);
        p[7] = (uint8_t)((fl >> 24) & 0xff);
        p += 8;
        if (IEEE80211_IS_CHAN_2GHZ(chan))
            n2++;
        else
            n5++;
    }
    buf[8] = (uint8_t)n2;
    buf[9] = (uint8_t)n5;
    buf[10] = 0;    /* n_6ch */
    buf[11] = 0;
    seq = mcuSendCmd(MCU_CE_CMD_SET_CHAN_DOMAIN, buf, (size_t)(p - buf));
    return seq < 0 ? EIO : 0;
}

/*
 * P3 pre-init: rate/tx-power tables (OpenBSD mt7921_mcu_set_rate_txpower ->
 * mt7921_mcu_rate_txpower_band -> mt7921_mcu_build_sku).
 * Payload per batch: struct mt76_connac_tx_power_limit_tlv (44 bytes) followed
 * by up to 8 x struct mt76_connac_sku_tlv {u8 channel; s8 pwr_limit[161];}.
 * Sent via CE SET_RATE_TX_POWER (0x0004005d), fire-and-forget.
 */
struct mtk_sku_tlv {
    uint8_t channel;
    int8_t pwr_limit[MT_SKU_POWER_LIMIT];
} __attribute__((packed));

struct mtk_tx_power_limit_tlv {
    uint8_t ver;
    uint8_t pad0;
    uint16_t len;
    uint8_t n_chan;
    uint8_t band;
    uint8_t last_msg;
    uint8_t pad1;
    uint8_t alpha2[4];
    uint8_t pad2[32];
} __attribute__((packed));

static void
mtk_build_sku(int band, int8_t *sku)
{
    int i, offset = 4;

    memset(sku, 127, MT_SKU_POWER_LIMIT);
    if (band == MT_TX_PWR_BAND_2GHZ)
        memset(sku, 0x28, 4);           /* cck */
    memset(sku + offset, 0x28, 8);      /* ofdm */
    offset += 8;
    for (i = 0; i < 2; i++) {           /* ht */
        memset(sku + offset, 0x28, 8);
        offset += 8;
    }
    sku[offset++] = 0x28;
    for (i = 0; i < 4; i++) {           /* vht: 10 of 12 bytes on purpose */
        memset(sku + offset, 0x28, 10);
        offset += 12;
    }
    for (i = 0; i < 7; i++) {           /* he */
        memset(sku + offset, 0x28, 12);
        offset += 12;
    }
}

int MtkMwx::
mcuRateTxpowerBand(int band, const uint8_t *chans, int n_chans, int is_last)
{
    static uint8_t buf[sizeof(struct mtk_tx_power_limit_tlv) +
                        8 * sizeof(struct mtk_sku_tlv)];
    const int batch_size = 8;
    int idx = 0;

    while (idx < n_chans) {
        struct mtk_tx_power_limit_tlv *hdr = (struct mtk_tx_power_limit_tlv *)buf;
        struct mtk_sku_tlv *sku = (struct mtk_sku_tlv *)(hdr + 1);
        int num_ch = batch_size, j;

        memset(buf, 0, sizeof(buf));
        hdr->band = (uint8_t)band;
        hdr->alpha2[0] = '0';
        hdr->alpha2[1] = '0';
        if (n_chans - idx < batch_size) {
            num_ch = n_chans - idx;
            if (is_last)
                hdr->last_msg = 1;
        }
        hdr->n_chan = (uint8_t)num_ch;
        for (j = 0; j < num_ch; j++, idx++) {
            sku[j].channel = chans[idx];
            mtk_build_sku(band, sku[j].pwr_limit);
        }
        if (mcuSendCmd(MCU_CE_CMD_SET_RATE_TX_POWER, buf,
                       sizeof(*hdr) + (size_t)num_ch * sizeof(*sku)) < 0)
            return EIO;
    }
    return 0;
}

int MtkMwx::
mcuSetRateTxpower()
{
    static const uint8_t chan_2g[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
    };
    static const uint8_t chan_5g[] = {
        36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64,
        100, 102, 104, 106, 108, 110, 112, 114, 116, 118, 120, 122,
        124, 126, 128, 132, 134, 136, 138, 140, 142, 144, 149, 151,
        153, 155, 157, 159, 161, 165
    };
    int has2 = (fNicHwPath & 0x01) != 0;
    int has5 = (fNicHwPath & 0x02) != 0;
    int rv = 0;

    if (has2)
        rv = mcuRateTxpowerBand(MT_TX_PWR_BAND_2GHZ, chan_2g,
                                (int)sizeof(chan_2g), !has5);
    if (rv == 0 && has5)
        rv = mcuRateTxpowerBand(MT_TX_PWR_BAND_5GHZ, chan_5g,
                                (int)sizeof(chan_5g), 1);
    return rv;
}

/*
 * P3 pre-init: MAC register init (OpenBSD mwx_mac_init / mwx_mac_init_band /
 * mwx_mac_reset_counters / mwx_mac_wtbl_update).
 */
int MtkMwx::
wtblUpdate(uint32_t idx)
{
    uint32_t val = (idx & MT_WTBL_UPDATE_WLAN_IDX_MASK) |
                   MT_WTBL_UPDATE_ADM_COUNT_CLEAR;
    regRmw(MT_WTBL_UPDATE, val, MT_WTBL_UPDATE_WLAN_IDX_MASK);
    return regPoll(MT_WTBL_UPDATE, 0, MT_WTBL_UPDATE_BUSY, 5000);
}

void MtkMwx::
macInitBand(uint32_t band)
{
    /* tx count control timer */
    regRmw(MT_TMAC_CTCR0(band), 0x3f, MT_TMAC_CTCR0_INS_DDLMT_REFTIME);
    regRmw(MT_TMAC_CTCR0(band),
           MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN | MT_TMAC_CTCR0_INS_DDLMT_EN,
           MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN | MT_TMAC_CTCR0_INS_DDLMT_EN);
    /* enable MIB rx time reporting */
    regRmw(MT_WF_RMAC_MIB_TIME0(band), MT_WF_RMAC_MIB_RXTIME_EN, MT_WF_RMAC_MIB_RXTIME_EN);
    regRmw(MT_WF_RMAC_MIB_AIRTIME0(band), MT_WF_RMAC_MIB_RXTIME_EN, MT_WF_RMAC_MIB_RXTIME_EN);
    /* enable MIB tx-rx time reporting */
    regRmw(MT_MIB_SCR1(band), MT_MIB_TXDUR_EN, MT_MIB_TXDUR_EN);
    regRmw(MT_MIB_SCR1(band), MT_MIB_RXDUR_EN, MT_MIB_RXDUR_EN);
    /* set max RX length, disable rx rate report */
    regRmw(MT_DMA_DCR0(band), 1536U << MT_DMA_DCR0_MAX_RX_LEN_SHIFT,
           MT_DMA_DCR0_MAX_RX_LEN_MASK);
    regRmw(MT_DMA_DCR0(band), 0, MT_DMA_DCR0_RXD_G5_EN);
    /* RCPI mode 0 / param 3 */
    regRmw(MT_WTBLOFF_TOP_RSCR(band),
           (0U << MT_WTBLOFF_TOP_RSCR_RCPI_MODE_SHIFT) |
           (0x3U << MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_SHIFT),
           MT_WTBLOFF_TOP_RSCR_RCPI_MODE_MASK |
           MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_MASK);
    /* allow beacons from other BSS while scanning (clear DROP_OTHER_BEACON) */
    regRmw(MT_WF_RFCR(band), 0, MT_WF_RFCR_DROP_OTHER_BEACON);
}

/*
 * Program TMAC IFS/timeout timing like Linux mt792x_mac_set_timeing() (called
 * from mt7921_set_channel after CHANNEL_SWITCH and from coverage-class
 * changes) and OpenBSD mt7921_mac_set_timing().  Without this the registers
 * keep their reset/firmware defaults; ICR0 carries EIFS/RIFS/SIFS/slot-time
 * used by the MAC TX scheduler and CDTR/ODTR carry the ACK/CTS timeouts.
 * Our MT_BAND_ADDR() band numbering follows the OpenBSD table (band 0 maps
 * to the LMAC BN1 window), whereas Linux writes band 0; program both band
 * windows with the same values so the active MAC is covered either way.
 */
void MtkMwx::
macSetTiming(struct ieee80211_channel *chan)
{
    bool is5g = chan != NULL && IEEE80211_IS_CHAN_5GHZ(chan);
    /* Follow Linux mt7915_mac_set_timing()'s mt7916 branch (the MT7922
     * TMAC uses the mt7916 register layout): 5 GHz EIFS=84, RIFS=2,
     * SIFS=10, slot=9; 2.4 GHz sets ICR1 EIFS_CCK=314, EIFS=78, RIFS=2,
     * SIFS=10, slot=20.  CDTR/ODTR carry canonical 0x003000e7/0x001c003c
     * (ODTR verified on hardware: default 0x00380078 gave tx_delay ~107
     * and ping ~6.0 ms, canonical 0x001c003c gives tx_delay ~74 and ping
     * ~5.0 ms). */
    uint32_t eifs = is5g ? 84U : 78U;
    uint32_t sifs = 10U;
    /* 5 GHz always uses short slot (9 us); 2.4 GHz assume long slot (20 us). */
    uint32_t slottime = is5g ? 9U : 20U;
    uint32_t icr = eifs | MT_IFS_RIFS_DEF |
                   (sifs << MT_IFS_SIFS_SHIFT) |
                   (slottime << MT_IFS_SLOT_SHIFT);
    uint32_t cfend = MT_CFEND_RATE_DEFAULT;
    uint32_t b;
    char dg[160];

    for (b = 0; b < 2; b++) {
        regRmw(MT_ARB_SCR(b), MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE,
               MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
        IODelay(1);
        regWrite(MT_TMAC_CDTR(b), MT_TIMEOUT_CCK_DEF_VAL);
        regWrite(MT_TMAC_ODTR(b), MT_TIMEOUT_OFDM_DEF_VAL);
        regWrite(MT_TMAC_ICR0(b), icr);
        if (!is5g)
            regWrite(MT_TMAC_ICR1(b), MT_IFS_CCK_DEF_VAL);
        regRmw(MT_AGG_ACR0(b), cfend, MT_AGG_ACR_CFEND_RATE_MASK);
        regRmw(MT_ARB_SCR(b), 0, MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
        regWrite(MT_AGG_PCR0(b, 1), MT_AGG_PCR1_RTS_OFF_VAL);
    }
    snprintf(dg, sizeof(dg), "5g=%u eifs=%u sifs=%u slot=%u icr=%08x",
             is5g ? 1u : 0u, (unsigned)eifs, (unsigned)sifs,
             (unsigned)slottime, (unsigned)icr);
    hwProp("MtkMacTiming", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
    for (b = 0; b < 2; b++) {
        snprintf(dg, sizeof(dg),
                 "cdtr=%08x odtr=%08x icr0=%08x icr1=%08x acr=%08x arb=%08x",
                 (unsigned)regRead(MT_TMAC_CDTR(b)),
                 (unsigned)regRead(MT_TMAC_ODTR(b)),
                 (unsigned)regRead(MT_TMAC_ICR0(b)),
                 (unsigned)regRead(MT_TMAC_ICR1(b)),
                 (unsigned)regRead(MT_AGG_ACR0(b)),
                 (unsigned)regRead(MT_ARB_SCR(b)));
        hwProp(b == 0 ? "MtkMacTmg0" : "MtkMacTmg1", dg);
        XYLog("%s: band%u %s\n", __FUNCTION__, (unsigned)b, dg);
    }
}

void MtkMwx::
macSetSlot(uint32_t slottime)
{
    uint32_t b;
    char dg[128];

    for (b = 0; b < 2; b++) {
        regRmw(MT_ARB_SCR(b), MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE,
               MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
        IODelay(1);
        regRmw(MT_TMAC_ICR0(b),
               (slottime & 0x7fU) << MT_IFS_SLOT_SHIFT,
               0x7fU << MT_IFS_SLOT_SHIFT);
        regRmw(MT_ARB_SCR(b), 0, MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
    }
    snprintf(dg, sizeof(dg), "slot=%u rb0=%08x rb1=%08x",
             (unsigned)slottime,
             (unsigned)regRead(MT_TMAC_ICR0(0)),
             (unsigned)regRead(MT_TMAC_ICR0(1)));
    hwProp("MtkMacTiming", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
}

int MtkMwx::
hwMacInit()
{
    int i, rv;
    char dg[40];

    if (fHwType == MWX_HW_MT7925) {
        hwProp("MtkMacInit", "skipped-mt7925");
        return 0;
    }
    hwProp("MtkMacInit", "probing");
    regRmw(MT_MDP_DCR1, 1536U << MT_MDP_DCR1_MAX_RX_LEN_SHIFT,
           MT_MDP_DCR1_MAX_RX_LEN_MASK);
    /* Hardware RX A-MSDU de-aggregation / header translation offloads stay
     * DISABLED: with DAMSDU_EN set the hardware tags A-MSDU MPDUs (RXD4
     * payload_format) and inserts a 2-byte gap after the 802.11 header; for
     * some frames (payload_format=3 "first A-MSDU frame") it mis-tagged /
     * truncated the MPDU causing 100% CCMP MIC failures on those frames
     * (~3.5% of A-MSDU MPDUs -> TCP loss collapse).  With both offloads
     * clear (matching pre-offload Linux mt7921) the MAC delivers plain
     * 802.11 MPDUs (payload_format=0) and the CCMP (hw or sw) +
     * ieee80211_amsdu_decap path handles A-MSDU in A-MPDU cleanly. */
    regRmw(MT_MDP_DCR0, 0, MT_MDP_DCR0_DAMSDU_EN);
    regRmw(MT_MDP_DCR0, 0, MT_MDP_DCR0_RX_HDR_TRANS_EN);
    hwProp("MtkHwCrypto", fHwCrypto ? "default state=on" : "default state=off");
    for (i = 0; i < MWX_WTBL_SIZE; i++) {
        rv = wtblUpdate((uint32_t)i);
        if (rv != 0) {
            snprintf(dg, sizeof(dg), "unavailable:wtbl%d", i);
            hwProp("MtkMacInit", dg);
            XYLog("%s: WTBL update %d failed\n", __FUNCTION__, i);
            return rv;
        }
    }
    macInitBand(0);
    macInitBand(1);
    {
        int rvrt = mcuSetRtsThreshold(0x92bU, 2U);
        uint32_t pcr1 = regRead(MT_AGG_PCR0(1, 1));
        if (pcr1 != MT_AGG_PCR1_RTS_OFF_VAL) {
            regWrite(MT_AGG_PCR0(1, 1), MT_AGG_PCR1_RTS_OFF_VAL);
            regWrite(MT_AGG_PCR0(0, 1), MT_AGG_PCR1_RTS_OFF_VAL);
            pcr1 = regRead(MT_AGG_PCR0(1, 1));
        }
        snprintf(dg, sizeof(dg), "ok rv=%d pcr1=%08x", rvrt, (unsigned)pcr1);
        hwProp("MtkProtectCtrl", dg);
        XYLog("%s: PROTECT_CTRL rv=%d pcr1=%08x\n", __FUNCTION__, rvrt,
              (unsigned)pcr1);
    }
    fMacInited = true;
    hwProp("MtkMacInit", "ok");
    return 0;
}

void MtkMwx::
macResetCounters()
{
    int i;
    uint32_t b;

    /* Our MT_BAND_ADDR(1) is the active hardware LMAC BN0 (0x820e....);
     * reset/read counters on both windows since the active band numbering
     * is inverted relative to Linux's MT_BAND_ADDR(0)=BN0. */
    for (b = 0; b < 2; b++) {
        for (i = 0; i < 4; i++) {
            (void)regRead(MT_TX_AGG_CNT(b, i));
            (void)regRead(MT_TX_AGG_CNT2(b, i));
        }
        (void)regRead(MT_MIB_SDR9(b));
        (void)regRead(MT_MIB_SDR36(b));
        (void)regRead(MT_MIB_SDR37(b));
        regRmw(MT_WF_RMAC_MIB_TIME0(b), MT_WF_RMAC_MIB_RXTIME_CLR, MT_WF_RMAC_MIB_RXTIME_CLR);
        regRmw(MT_WF_RMAC_MIB_AIRTIME0(b), MT_WF_RMAC_MIB_RXTIME_CLR, MT_WF_RMAC_MIB_RXTIME_CLR);
    }
}

/*
 * P3 pre-init: UNI add_dev + EDCA (OpenBSD mwx_mcu_uni_add_dev /
 * mt7921_mcu_set_tx).
 * UNI responses carry struct mt7921_mcu_uni_event {u8 cid; u8 pad[3];
 * le32 status} as the first 8 payload bytes; status 0 means success.
 */
int MtkMwx::
mcuSendWaitStatus(uint32_t cmd, const void *data, size_t len, uint32_t *status)
{
    return mcuSendWaitStatusT(cmd, data, len, status, 3000);
}

int MtkMwx::
mcuSendWaitStatusT(uint32_t cmd, const void *data, size_t len, uint32_t *status, int timeoutMs)
{
    int seq, rv;

    seq = mcuSendCmd(cmd, data, len);
    if (seq < 0)
        return seq;
    rv = mcuWaitResp((uint8_t)seq, NULL, timeoutMs);
    if (rv != 0)
        return rv;
    fMcuLastSeq = (uint8_t)seq;
    fMcuLastRspLen = fMcuWaitRspLen[seq] > sizeof(fMcuLastRsp) ?
                     (uint8_t)sizeof(fMcuLastRsp) : fMcuWaitRspLen[seq];
    memcpy(fMcuLastRsp, fMcuWaitRsp[seq], fMcuLastRspLen);
    if (status != NULL) {
        uint32_t st = 0;
        if (fMcuWaitRspLen[seq] >= 8)
            st = (uint32_t)fMcuWaitRsp[seq][4] | ((uint32_t)fMcuWaitRsp[seq][5] << 8) |
                 ((uint32_t)fMcuWaitRsp[seq][6] << 16) | ((uint32_t)fMcuWaitRsp[seq][7] << 24);
        *status = st;
    }
    return 0;
}

int MtkMwx::
mcuUniAddDev(bool enable)
{
    struct {
        uint8_t omac_idx, band_idx;
        uint16_t pad;
        struct {
            uint16_t tag, len;
            uint8_t active, pad;
            uint8_t omac_addr[6];
        } __attribute__((packed)) tlv;
    } __attribute__((packed)) dev_req;
    struct {
        uint8_t bss_idx, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t active, omac_idx, hw_bss_idx, band_idx;
            uint32_t conn_type;
            uint8_t conn_state, wmm_idx;
            uint8_t bssid[6];
            uint16_t bmc_tx_wlan_idx;
            uint16_t bcn_interval;
            uint8_t dtim_period, phymode;
            uint16_t sta_idx;
            uint16_t nonht_basic_phy;
            uint8_t phymode_ext, link_idx;
        } __attribute__((packed)) basic;
    } __attribute__((packed)) basic_req;
    uint32_t st = 0;
    int rv;

    if (fHwType == MWX_HW_MT7925) {
        uint8_t dev[MWX7925_CFG_DEV_INFO_REQ_SIZE];
        uint8_t bss[36];
        uint8_t mac[6];
        const uint8_t *src = fHaveMac ? fRealMac : kMtkStubMac;
        if (fIc != NULL)
            src = fIc->ic_myaddr;
        memcpy(mac, src, 6);
        if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0)
            memcpy(mac, fHaveMac ? fRealMac : kMtkStubMac, 6);
        memset(dev, 0, sizeof(dev));
        (void)mwx7925CfgBuildDevInfoActive(dev, sizeof(dev), 0, 0xff, 0,
                                           enable, mac);
        memset(bss, 0, sizeof(bss));
        bss[0] = 0;
        mwx7925TlvWriteHdr(bss + 4, MWX7925_UNI_BSS_INFO_BASIC,
                           (uint16_t)MWX7925_BSS_BASIC_TLV_SIZE);
        bss[8] = enable ? 1 : 0;
        bss[11] = 0xff;
        mwx7925PutLe32(bss + 12, MWX7925_BSS_CONN_TYPE_STA);
        bss[16] = 1;
        mwx7925PutLe16(bss + 24, 19);
        mwx7925PutLe16(bss + 30, 19);
        if (enable) {
            rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE,
                                   dev, sizeof(dev), &st);
            if (rv == 0 && st == 0)
                rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE,
                                       bss, sizeof(bss), &st);
        } else {
            rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE,
                                   bss, sizeof(bss), &st);
            if (rv == 0 && st == 0)
                rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE,
                                       dev, sizeof(dev), &st);
        }
        fAddDevStatus = st;
        hwProp("MtkAddDev", rv == 0 && st == 0 ? "ok" : "unavailable:mt7925");
        return rv != 0 ? rv : (st == 0 ? 0 : EIO);
    }

    memset(&dev_req, 0, sizeof(dev_req));
    memset(&basic_req, 0, sizeof(basic_req));

    dev_req.tlv.tag = htole16(DEV_INFO_ACTIVE);
    dev_req.tlv.len = htole16((uint16_t)sizeof(dev_req.tlv));
    dev_req.tlv.active = enable ? 1 : 0;
    {
        uint8_t mac[6];
        const uint8_t *src = (fHaveMac ? fRealMac : kMtkStubMac);
        if (fIc != NULL) {
            /* Ref: Arxusion/AirportMtkWlan: the vif answers to the current
             * address (macOS private Wi-Fi address), not the factory one. */
            src = fIc->ic_myaddr;
        }
        memcpy(mac, src, 6);
        if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0)
            memcpy(mac, fHaveMac ? fRealMac : kMtkStubMac, 6);
        memcpy(dev_req.tlv.omac_addr, mac, 6);
    }

    basic_req.bss_idx = 0;
    basic_req.basic.tag = htole16(UNI_BSS_INFO_BASIC);
    basic_req.basic.len = htole16((uint16_t)sizeof(basic_req.basic));
    basic_req.basic.active = enable ? 1 : 0;
    basic_req.basic.omac_idx = 0;
    basic_req.basic.hw_bss_idx = 0;
    basic_req.basic.band_idx = 0;
    basic_req.basic.conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
    basic_req.basic.conn_state = 1;
    basic_req.basic.wmm_idx = 0;
    basic_req.basic.bmc_tx_wlan_idx = htole16(MWX_WTBL_RESERVED);
    basic_req.basic.sta_idx = htole16(MWX_WTBL_RESERVED);

    if (enable) {
        rv = mcuSendWaitStatus(MCU_UNI_CMD_DEV_INFO_UPDATE, &dev_req,
                               sizeof(dev_req), &st);
        if (rv == 0 && st == 0)
            rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &basic_req,
                                   sizeof(basic_req), &st);
    } else {
        rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &basic_req,
                               sizeof(basic_req), &st);
        if (rv == 0 && st == 0)
            rv = mcuSendWaitStatus(MCU_UNI_CMD_DEV_INFO_UPDATE, &dev_req,
                                   sizeof(dev_req), &st);
    }
    fAddDevStatus = st;
    if (rv != 0)
        return rv;
    return st == 0 ? 0 : EIO;
}

int MtkMwx::
mcuSetEdca(struct ieee80211com *ic)
{
    if (fHwType == MWX_HW_MT7925) {
        /* P10-4u: Linux/MT7925 EDCA TLV queue order is VO,VI,BE,BK
         * (queue 0..3); net80211 ic_edca_ac is WMM ACI order BE,BK,VI,VO
         * (0..3), populated from the AP WME Parameter IE (or defaults).
         * Map each queue to its net80211 AC and override defaults when
         * valid, as WTLWireless edca() does. */
        static const struct Mwx7925CfgEdcaParam def[4] = {
            { 2, 2, 3, 47 },    /* VO */
            { 2, 3, 4, 94 },    /* VI */
            { 3, 4, 10, 0 },    /* BE */
            { 7, 4, 10, 0 }     /* BK */
        };
        static const uint8_t toNet[4] = { 3, 2, 0, 1 };
        struct Mwx7925CfgEdcaParam p[4];
        uint8_t req[MWX7925_CFG_EDCA_REQ_SIZE];
        char dg[160];
        int rv, i, srcAp = 0;

        for (i = 0; i < 4; i++) {
            p[i] = def[i];
            if (ic != NULL) {
                const struct ieee80211_edca_ac_params *q =
                    &ic->ic_edca_ac[toNet[i]];
                if (q->ac_aifsn != 0 && q->ac_ecwmin != 0 &&
                    q->ac_ecwmax != 0) {
                    p[i].aifs = (uint8_t)q->ac_aifsn;
                    p[i].cwMin = (uint8_t)q->ac_ecwmin;
                    p[i].cwMax = (uint8_t)q->ac_ecwmax;
                    p[i].txop = (uint16_t)q->ac_txoplimit;
                    srcAp = 1;
                }
            }
        }
        if (mwx7925CfgBuildEdca(req, sizeof(req), 0, p) < 0)
            return EINVAL;
        rv = mcuSendWait(MWX7925_MCU_UNI_CMD_EDCA_UPDATE, req, sizeof(req), NULL);
        hwProp("MtkSetTx", rv == 0 ? "ok" : "unavailable:send");
        snprintf(dg, sizeof(dg),
                 "%s src=%s aifs=%u/%u/%u/%u cw=%u-%u/%u-%u/%u-%u/%u-%u",
                 rv == 0 ? "ok" : "unavailable", srcAp ? "ap" : "def",
                 (unsigned)p[0].aifs, (unsigned)p[1].aifs,
                 (unsigned)p[2].aifs, (unsigned)p[3].aifs,
                 (unsigned)p[0].cwMin, (unsigned)p[0].cwMax,
                 (unsigned)p[1].cwMin, (unsigned)p[1].cwMax,
                 (unsigned)p[2].cwMin, (unsigned)p[2].cwMax,
                 (unsigned)p[3].cwMin, (unsigned)p[3].cwMax);
        hwProp("MtkEdca", dg);
        return rv;
    }
    struct mtk_edca {
        uint16_t cw_min, cw_max, txop, aifs;
        uint8_t guardtime, acm;
    } __attribute__((packed));
    struct {
        struct mtk_edca edca[4];
        uint8_t bss_idx, qos, wmm_idx, pad;
    } __attribute__((packed)) req;
    /* Hardware EDCA array order per Linux mt7921_mcu_set_tx():
     *   to_aci[] = { 1, 0, 2, 3 } over mac80211 AC order (VO,VI,BE,BK)
     *   => hw[0]=VI, hw[1]=VO, hw[2]=BE, hw[3]=BK.
     * net80211 ic_edca_ac order is WMM order (BE,BK,VI,VO) as in OpenBSD
     * EDCA_AC_*; map each net80211 AC to its hardware slot. */
    static const uint8_t n8102hw[4] = { 0, 1, 2, 3 }; /* BE,BK,VI,VO (firmware maps q_idx via to_aci={1,0,2,3}; q1=BE->edca0) */
    /* Fallback 5 GHz defaults (net80211 ieee80211_edca_table 11A / WMM). */
    static const struct { uint16_t cw_min, cw_max, txop, aifs; } def[4] = {
        { 4, 10, 0, 3 },   /* BE */
        { 4, 10, 0, 7 },   /* BK */
        { 3, 4, 94, 2 },   /* VI */
        { 2, 3, 47, 2 },   /* VO */
    };
    int aci, src_tag = 0;
    char dg[192];
    int dl = 0;
    uint32_t pcwmin[4], pcwmax[4], ptxop[4], paifs[4];
    int prof = fEdcaProfile;
    int i;

    /* P7 diagnostic EDCA profile sweep (selectable via MTED marker):
     * 0: all 1/1/1/0   1: aifs2   2: aifs3   3: aifs5
     * 4: cw 4/4 aifs1  5: cw 8/10 aifs1  6: txop 30 aifs1/cw1
     * 7: aifs = idx+1  8: aifs = 4-idx   10: cw_min/max = 1<<idx
     * 9: original AP WMM params (Linux to_aci mapping). */
    for (i = 0; i < 4; i++) {
        pcwmin[i] = 1; pcwmax[i] = 1; ptxop[i] = 0; paifs[i] = 1;
    }
    switch (prof) {
    case 0: break;
    case 1: for (i = 0; i < 4; i++) paifs[i] = 2; break;
    case 2: for (i = 0; i < 4; i++) paifs[i] = 3; break;
    case 3: for (i = 0; i < 4; i++) paifs[i] = 5; break;
    case 4: for (i = 0; i < 4; i++) { pcwmin[i] = 4; pcwmax[i] = 4; } break;
    case 5: for (i = 0; i < 4; i++) { pcwmin[i] = 8; pcwmax[i] = 10; } break;
    case 6: for (i = 0; i < 4; i++) ptxop[i] = 30; break;
    case 7: for (i = 0; i < 4; i++) paifs[i] = (uint32_t)(i + 1); break;
    case 8: for (i = 0; i < 4; i++) paifs[i] = (uint32_t)(4 - i); break;
    case 10: for (i = 0; i < 4; i++) {
                 pcwmin[i] = 1U << i; pcwmax[i] = 1U << i;
             } break;
    case 11: for (i = 0; i < 4; i++) { pcwmin[i] = 8; pcwmax[i] = 10; } break;
    case 12: for (i = 0; i < 4; i++) paifs[i] = 0; break;
    case 13: for (i = 0; i < 4; i++) paifs[i] = 15; break;
    case 14: for (i = 0; i < 4; i++) {
                 pcwmin[i] = 1; pcwmax[i] = 1; paifs[i] = 1;
                 ptxop[i] = 94; /* 94*32us = 3ms TXOP (vendor/nekodrop) */
             } break;
    default: prof = 9; break;
    }
    memset(&req, 0, sizeof(req));
    if (prof == 9) {
        int src_ap = 0;
        for (aci = 0; aci < 4; aci++) {
            uint32_t cwmin = def[aci].cw_min, cwmax = def[aci].cw_max;
            uint32_t txop = def[aci].txop, aifs = def[aci].aifs;
            uint8_t hw = n8102hw[aci & 3];
            int acm = 0;

            if (ic != NULL) {
                const struct ieee80211_edca_ac_params *ac = &ic->ic_edca_ac[aci];
                if (ac->ac_aifsn != 0 && ac->ac_ecwmin != 0 && ac->ac_ecwmax != 0) {
                    cwmin = ac->ac_ecwmin;
                    cwmax = ac->ac_ecwmax;
                    txop = ac->ac_txoplimit;
                    aifs = ac->ac_aifsn;
                    acm = ac->ac_acm & 1;
                    src_ap = 1;
                }
            }
            req.edca[hw].cw_min = htole16((uint16_t)cwmin);
            req.edca[hw].cw_max = htole16((uint16_t)cwmax);
            req.edca[hw].txop = htole16((uint16_t)txop);
            req.edca[hw].aifs = htole16((uint16_t)aifs);
            req.edca[hw].acm = (uint8_t)acm;
            dl += snprintf(dg + dl, sizeof(dg) - (size_t)dl,
                           "%shw%u=%u/%u/%u/%u", dl ? " " : "", (unsigned)hw,
                           (unsigned)cwmin, (unsigned)cwmax, (unsigned)aifs,
                           (unsigned)txop);
        }
        src_tag = src_ap ? 1 : 0;
    } else {
        for (i = 0; i < 4; i++) {
            req.edca[i].cw_min = htole16((uint16_t)pcwmin[i]);
            req.edca[i].cw_max = htole16((uint16_t)pcwmax[i]);
            req.edca[i].txop = htole16((uint16_t)ptxop[i]);
            req.edca[i].aifs = htole16((uint16_t)paifs[i]);
            req.edca[i].acm = 0;
            dl += snprintf(dg + dl, sizeof(dg) - (size_t)dl,
                           "%shw%u=%u/%u/%u/%u", dl ? " " : "", (unsigned)i,
                           (unsigned)pcwmin[i], (unsigned)pcwmax[i],
                           (unsigned)paifs[i], (unsigned)ptxop[i]);
        }
        src_tag = 2;
    }
    req.bss_idx = 0;
    /* WMM active (matches Linux vif->bss_conf.qos for a WMM AP). */
    req.qos = (ic != NULL && (ic->ic_flags & IEEE80211_F_QOS)) ? 1 : 0;
    req.wmm_idx = 0;
    {
        int rv = mcuSendCmd(MCU_CE_CMD_SET_EDCA_PARMS, &req, sizeof(req)) < 0 ? EIO : 0;
        char pd[260];
        snprintf(pd, sizeof(pd), "%s qos=%u src=%s prof=%d %s",
                 rv == 0 ? "ok" : "unavailable", (unsigned)req.qos,
                 src_tag == 1 ? "ap" : (src_tag == 2 ? "exp" : "def"),
                 prof, dg);
        hwProp("MtkEdca", pd);
        return rv;
    }
}

/* ========================================================================
 * P4: 802.11 TX path (data ring 0xd4300) + channel switch + STA_REC_UPDATE
 * Ported from OpenBSD sys/dev/pci/if_mwx.c:
 *   mwx_tx / mt7921_mac_write_txwi(_80211) / mwx_txwi_enqueue /
 *   mwx_dma_txwi_enqueue / mt7921_mcu_set_chan_info /
 *   mt7921_mac_sta_update (+ add basic/phy/ra/state/wtbl TLVs).
 *
 * TX buffer layout (mtk_txwi_hdr, 64 bytes): 32-byte hw txwi followed by
 * the 32-byte hw TXP (msdu_id[4] + ptr[2]); ring descriptor buf0 points to
 * this buffer (len 64, LAST_SEC0), TXP ptr[0] points to the 802.11 frame.
 * ======================================================================== */

static void *
mtk_append_tlv(uint8_t *buf, size_t *off, size_t cap, uint16_t tag,
               size_t total_len, uint16_t *num)
{
    struct mtk_tlv_hdr *h;

    if (total_len < sizeof(*h) || *off + total_len > cap)
        return NULL;
    h = (struct mtk_tlv_hdr *)(buf + *off);
    h->tag = htole16(tag);
    h->len = htole16((uint16_t)total_len);
    memset((uint8_t *)h + sizeof(*h), 0, total_len - sizeof(*h));
    *off += total_len;
    if (num != NULL)
        (*num)++;
    return h;
}

static uint8_t
mtk_phy_mode_v2(struct ieee80211_node *ni)
{
    uint8_t mode = 0;

    if (ni == NULL || ni->ni_chan == NULL)
        return PHY_TYPE_BIT_OFDM;
    if (IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) {
        mode |= PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP;
        if (ieee80211_node_supports_ht(ni))
            mode |= PHY_TYPE_BIT_HT;
    } else if (IEEE80211_IS_CHAN_5GHZ(ni->ni_chan)) {
        mode |= PHY_TYPE_BIT_OFDM;
        if (ieee80211_node_supports_ht(ni))
            mode |= PHY_TYPE_BIT_HT;
        if (ieee80211_node_supports_vht(ni))
            mode |= PHY_TYPE_BIT_VHT;
    }
    return mode;
}

/*
 * P5: station BSS info at association (Linux mt76_connac_mcu_uni_add_bss).
 * Our pre-init add_dev sends UNI_BSS_INFO_BASIC with zeros; firmware needs
 * the real BSSID, beacon interval, DTIM period, phymode and QoS flag to run
 * its beacon/TIM and power-save bookkeeping. Without them the link showed
 * ~100 ms downlink delivery stalls and poor throughput.
 */
int MtkMwx::
mcuUpdateBss(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    if (fHwType == MWX_HW_MT7925)
        return mwx7925BssUpdate(ic, ni, true,
                                ni != NULL && ni->ni_associd != 0, "update");
    struct {
        uint8_t bss_idx, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t active, omac_idx, hw_bss_idx, band_idx;
            uint32_t conn_type;
            uint8_t conn_state, wmm_idx;
            uint8_t bssid[6];
            uint16_t bmc_tx_wlan_idx;
            uint16_t bcn_interval;
            uint8_t dtim_period, phymode;
            uint16_t sta_idx;
            uint16_t nonht_basic_phy;
            uint8_t phymode_ext, link_idx;
        } __attribute__((packed)) basic;
        struct {
            uint16_t tag, len;
            uint8_t qos, pad[3];
        } __attribute__((packed)) qos;
        struct {
            uint16_t tag, len;
            uint8_t control_channel, center_chan, center_chan2, bw;
            uint8_t tx_streams, rx_streams, short_st, ht_op_info;
            uint8_t sco, band, pad[2];
        } __attribute__((packed)) rlm;
        struct {
            uint16_t tag, len;
            uint8_t slot_valid, sifs_valid, rifs_valid, eifs_valid;
            uint16_t slot_time, sifs_time, rifs_time, eifs_time;
            uint8_t eifs_cck_valid, pad;
            uint16_t eifs_cck_time;
        } __attribute__((packed)) ifs;
    } __attribute__((packed)) req;
    uint32_t st = 0;
    uint16_t bcn = 100;
    uint8_t dtim = 1, mode = 0;
    int rv;

    if (ic == NULL || ni == NULL)
        return EINVAL;
    memset(&req, 0, sizeof(req));
    req.bss_idx = 0;
    req.basic.tag = htole16(UNI_BSS_INFO_BASIC);
    req.basic.len = htole16((uint16_t)sizeof(req.basic));
    req.basic.active = 1;
    req.basic.omac_idx = 0;
    req.basic.hw_bss_idx = 0;
    req.basic.band_idx = 0;
    req.basic.conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
    req.basic.conn_state = 0;   /* Linux add_bss(enable=true): !enable */
    req.basic.wmm_idx = 0;
    if ((ni->ni_bssid[0] | ni->ni_bssid[1] | ni->ni_bssid[2] |
         ni->ni_bssid[3] | ni->ni_bssid[4] | ni->ni_bssid[5]) != 0)
        memcpy(req.basic.bssid, ni->ni_bssid, 6);
    else
        memcpy(req.basic.bssid, ni->ni_macaddr, 6);
    req.basic.bmc_tx_wlan_idx = htole16(MWX_WTBL_RESERVED);
    if (ni->ni_intval != 0)
        bcn = ni->ni_intval;
    if (ni->ni_dtimperiod != 0)
        dtim = ni->ni_dtimperiod;
    if (ni->ni_chan != NULL) {
        if (IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) {
            mode = PHY_MODE_B | PHY_MODE_G;
            if (ieee80211_node_supports_ht(ni))
                mode |= PHY_MODE_GN;
        } else {
            mode = PHY_MODE_A;
            if (ieee80211_node_supports_ht(ni))
                mode |= PHY_MODE_AN;
            if (ieee80211_node_supports_vht(ni))
                mode |= PHY_MODE_AC;
        }
    }
    req.basic.bcn_interval = htole16(bcn);
    req.basic.dtim_period = dtim;
    req.basic.phymode = mode;
    req.basic.sta_idx = htole16(MWX_WTBL_RESERVED);
    req.basic.nonht_basic_phy = htole16(mtk_phy_mode_v2(ni));
    req.basic.phymode_ext = 0;
    req.basic.link_idx = 0;
    req.qos.tag = htole16(UNI_BSS_INFO_QBSS);
    req.qos.len = htole16((uint16_t)sizeof(req.qos));
    req.qos.qos = (ni->ni_flags & IEEE80211_NODE_QOS) ? 1 : 0;
    /* Linux mt76_connac_mcu_uni_set_chctx(): UNI_BSS_INFO_RLM carries the
     * operating channel/bandwidth/streams/short-slot to firmware. */
    if (ni->ni_chan != NULL) {
        uint8_t ch = (uint8_t)ieee80211_mhz2ieee(ni->ni_chan->ic_freq,
                                                 ni->ni_chan->ic_flags);
        uint8_t streams = (ic->ic_sup_mcs[1] != 0) ? 2 : 1;
        if (streams > fNicNss && fNicNss != 0)
            streams = (uint8_t)fNicNss;
        req.rlm.tag = htole16(UNI_BSS_INFO_RLM);
        req.rlm.len = htole16((uint16_t)sizeof(req.rlm));
        req.rlm.control_channel = ch;
        req.rlm.center_chan = ch;
        req.rlm.center_chan2 = 0;
        req.rlm.bw = CMD_CBW_20MHZ;          /* 20MHz default */
        req.rlm.tx_streams = streams;
        req.rlm.rx_streams = streams;
        req.rlm.short_st = 1;                /* short slot time */
        req.rlm.ht_op_info = 0;              /* 20MHz: HT40 not allowed */
        req.rlm.sco = 0;
        /* Bandwidth from negotiated ni_chw (Linux mt76_connac_mcu_uni_set
         * chctx uses CMD_CBW_40/80, ht_op_info=4, sco=SCA/SCB for >20MHz). */
        if (ni->ni_chan->ic_center_freq1 != 0 &&
            ni->ni_chan->ic_center_freq1 != ni->ni_chan->ic_freq &&
            (ni->ni_chw == IEEE80211_CHAN_WIDTH_40 ||
             ni->ni_chw == IEEE80211_CHAN_WIDTH_80 ||
             (fHwType == MWX_HW_MT7922 &&
              ni->ni_chw == IEEE80211_CHAN_WIDTH_160))) {
            uint8_t cc = (uint8_t)ieee80211_mhz2ieee(
                ni->ni_chan->ic_center_freq1, ni->ni_chan->ic_flags);
            req.rlm.center_chan = cc;
            req.rlm.bw = (fHwType == MWX_HW_MT7922 &&
                          ni->ni_chw == IEEE80211_CHAN_WIDTH_160) ?
                         CMD_CBW_160MHZ :
                         ((ni->ni_chw == IEEE80211_CHAN_WIDTH_80) ?
                          CMD_CBW_80MHZ : CMD_CBW_40MHZ);
            req.rlm.ht_op_info = 4;          /* set HT 40M allowed (Linux) */
            if (ch < cc)
                req.rlm.sco = 1;             /* SCA */
            else if (ch > cc)
                req.rlm.sco = 3;             /* SCB */
        }
        req.rlm.band = IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) ? 1 : 0;
    }
    /* OpenBSD mwx_mcu_uni_add_bss() includes UNI_BSS_INFO_IFS_TIME with
     * short slot time (9us) for 5GHz; Linux programs the equivalent via
     * mt792x_mac_set_timeing().  Without it firmware uses default slot
     * timing, affecting EDCA/backoff and TX latency. */
    req.ifs.tag = htole16(UNI_BSS_INFO_IFS_TIME);
    req.ifs.len = htole16((uint16_t)sizeof(req.ifs));
    req.ifs.slot_valid = 1;
    req.ifs.slot_time = htole16((uint16_t)
        (fBssSlotOverride >= 0 ? fBssSlotOverride : IEEE80211_DUR_DS_SHSLOT));

    fBssBcnInt = bcn;
    fBssDtim = dtim;
    fBssPhymode = mode;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st);
    fBssBasicStatus = rv != 0 ? 0xffffffffU : st;
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

/*
 * UNI_BSS_INFO_BASIC association state update (Arxusion AirportMtkWlan
 * mt7921_mcu_set_associated_bss): conn_state=0 on RUN, 1 when leaving.
 * The firmware keeps per-BSS association state and the peer WCID together;
 * without BSS-off + STA_REC remove on leave, the next AUTH reuses wcid 1 on
 * a stale peer record and repeated reconnect cycles can wedge or coredump
 * the MT7921/MT7922 firmware.
 */
int MtkMwx::
mcuSetAssociatedBss(struct ieee80211com *ic, struct ieee80211_node *ni,
                    bool associated)
{
    if (fHwType == MWX_HW_MT7925)
        return mwx7925BssUpdate(ic, ni, true, associated, "assoc");
    struct {
        uint8_t bss_idx, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t active, omac_idx, hw_bss_idx, band_idx;
            uint32_t conn_type;
            uint8_t conn_state, wmm_idx;
            uint8_t bssid[6];
            uint16_t bmc_tx_wlan_idx;
            uint16_t bcn_interval;
            uint8_t dtim_period, phymode;
            uint16_t sta_idx;
            uint16_t nonht_basic_phy;
            uint8_t phymode_ext, link_idx;
        } __attribute__((packed)) basic;
    } __attribute__((packed)) req;
    uint8_t mode = 0;
    uint16_t bcn = 100;
    uint8_t dtim = 1;
    uint32_t st = 0;
    int rv;

    if (ic == NULL || ni == NULL)
        return EINVAL;
    memset(&req, 0, sizeof(req));
    req.bss_idx = 0;
    req.basic.tag = htole16(UNI_BSS_INFO_BASIC);
    req.basic.len = htole16((uint16_t)sizeof(req.basic));
    req.basic.active = 1;
    req.basic.conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
    req.basic.conn_state = associated ? 0 : 1;
    if ((ni->ni_bssid[0] | ni->ni_bssid[1] | ni->ni_bssid[2] |
         ni->ni_bssid[3] | ni->ni_bssid[4] | ni->ni_bssid[5]) != 0)
        memcpy(req.basic.bssid, ni->ni_bssid, 6);
    else
        memcpy(req.basic.bssid, ni->ni_macaddr, 6);
    req.basic.bmc_tx_wlan_idx = htole16(MWX_WTBL_RESERVED);
    if (ni->ni_intval != 0)
        bcn = ni->ni_intval;
    if (ni->ni_dtimperiod != 0)
        dtim = ni->ni_dtimperiod;
    if (ni->ni_chan != NULL) {
        if (IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) {
            mode = PHY_MODE_B | PHY_MODE_G;
            if (ieee80211_node_supports_ht(ni))
                mode |= PHY_MODE_GN;
        } else {
            mode = PHY_MODE_A;
            if (ieee80211_node_supports_ht(ni))
                mode |= PHY_MODE_AN;
            if (ieee80211_node_supports_vht(ni))
                mode |= PHY_MODE_AC;
        }
    }
    req.basic.bcn_interval = htole16(bcn);
    req.basic.dtim_period = dtim;
    req.basic.phymode = mode;
    req.basic.sta_idx = htole16(MWX_WTBL_RESERVED);
    req.basic.nonht_basic_phy = htole16(mtk_phy_mode_v2(ni));
    rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st);
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

void MtkMwx::
teardownPeer(struct ieee80211com *ic, const char *tag)
{
    uint8_t bss[6];
    bool oldInject;
    int brv, srv;

    if (ic == NULL || ic->ic_bss == NULL || !fStaAdded)
        return;
    if (!fFwLoaded || !fDmaInited || fMcuCoredump > 0 || fInReinit ||
        fSuspended)
        return;
    memcpy(bss, ic->ic_bss->ni_bssid, 6);
    oldInject = fInjectRx;
    fInjectRx = false;
    brv = mcuSetAssociatedBss(ic, ic->ic_bss, false);
    srv = mcuStaUpdate(ic, ic->ic_bss, false, false);
    fInjectRx = oldInject;
    if (srv == 0)
        fStaAdded = false;
    fKeyPairValid = false;
    fKeyGroupValid = false;
    memset(fTxBaActive, 0, sizeof(fTxBaActive));
    memset(fTxBaActReq, 0, sizeof(fTxBaActReq));
    memset(fTxBaStopReq, 0, sizeof(fTxBaStopReq));
    fTxBaPortSeen = 0;
    noteEvent("LEAVE %s b=%02x%02x%02x off=%d sta=%d",
              tag ? tag : "?", bss[0], bss[1], bss[2], brv, srv);
}

static void
mtkRecoverThread(thread_call_param_t p0, thread_call_param_t)
{
    MtkMwx *self = (MtkMwx *)p0;
    if (self != NULL)
        self->crashRecoveryThread();
}

/* Diagnostic: execute the same shutdownLeave() path used by
 * AirportMtk7922::systemWillShutdown() from a thread_call thread so the
 * leave TXS can be confirmed before an experiment reboot. */
static void
mtkShutdownLeaveThread(thread_call_param_t p0, thread_call_param_t)
{
    MtkMwx *self = (MtkMwx *)p0;
    if (self != NULL)
        self->shutdownLeave();
}

void MtkMwx::
crashRecoveryThread()
{
    serviceCrashRecovery();
    fRecoverScheduled = false;
}

/*
 * Firmware crash recovery (OpenBSD mwx_reset / Arxusion fullreset):
 * MCU_EVENT_COREDUMP, firmware SER STOP_DMA status or repeated MCU command
 * timeouts leave the MCU dead (all later commands fail/timeout).  Do a full
 * WFSYS reset + firmware reload via hwReinitFull() and replay the native
 * driver-reset lifecycle notifications so WCL/airportd rescan and rejoin.
 * Runs on a thread_call thread (not the controller workloop) because the
 * WCL lifecycle notifications take the WCL command gate.
 */
void MtkMwx::
serviceCrashRecovery()
{
    uint64_t t0;
    uint32_t reason, cd, st0;
    bool wasUp;
    int rv;

    if (!fCrashPending || fInReinit || fIc == NULL || !fHwMapped ||
        fSuspended)
        return;
    /* P10-4e: MT7925 uses the same full WFSYS reset + firmware reload +
     * preinit path (hwReinitFull has a Connac3 branch). */
    fLastRecoverTick = mach_absolute_time();
    fCrashPending = false;
    reason = fCrashReason;
    cd = fMcuCoredump;
    st0 = (uint32_t)fIc->ic_state;
    wasUp = (fIc->ic_if.if_flags & IFF_UP) != 0;
    t0 = mach_absolute_time();
    noteEvent("RECOVER #%u r=%u cd=%u st=%u",
              (unsigned)(fCrashRecoveries + 1), (unsigned)reason,
              (unsigned)cd, (unsigned)st0);
    MTK_ERR("RECOVER #%u r=%u cd=%u st=%u\n",
            (unsigned)(fCrashRecoveries + 1), (unsigned)reason,
            (unsigned)cd, (unsigned)st0);
    /* No over-the-air leave here: with a dead MCU it cannot be sent, and
     * with a live one it perturbs the AP (DEAUTH r=6 + WCLleave race)
     * without avoiding its stale window (see 22:02 test). */
    fInReinit = true;
    /* Use mgt=-1 so net80211 performs local teardown without sending mgmt
     * frames to a dead/stale AP (teardownPeer is skipped while fInReinit). */
    if (fIc->ic_state != IEEE80211_S_INIT)
        ieee80211_new_state(fIc, IEEE80211_S_INIT, -1);
    if (fIc->ic_if.if_flags & IFF_RUNNING)
        fIc->ic_if.if_flags &= ~IFF_RUNNING;
    fScanActive = false;
    fScanPending = false;
    fScanFastPending = false;
    fScanRestartReq = false;
    fScanTargetOnly = false;
    fScanTargetTried = false;
    fBgScanActive = 0;
    fBgScanReq = 0;
#ifdef AIRPORT_WCL
    mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_STOPPED);
    mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_RESET_BEGIN);
#endif
    rv = hwReinitFull();
    if (rv == 0 && wasUp) {
        bool deferD = fDeferDisable;
        fDeferDisable = false;
        if (!deferD && (fIc->ic_if.if_flags & IFF_UP))
            fIc->ic_if.if_flags |= IFF_RUNNING;
        fCrashRecoveries++;
        fMcuTimeoutStreak = 0;
        fCrashReason = 0;
        fCrashReported = false;
        if (fHwType != MWX_HW_MT7925)
            macApplyRtsThresh("recover");
        noteEvent("RECOVER ok #%u ms=%llu%s",
                  (unsigned)fCrashRecoveries,
                  (unsigned long long)
                  ((mach_absolute_time() - t0) / 1000000ULL),
                  deferD ? " defer" : "");
        MTK_ERR("RECOVER ok #%u ms=%llu%s\n",
                (unsigned)fCrashRecoveries,
                (unsigned long long)
                ((mach_absolute_time() - t0) / 1000000ULL),
                deferD ? " defer" : "");
#ifdef AIRPORT_WCL
        mtk_wcl_notify(fIc, IEEE80211_EVT_DRIVER_READY);
#endif
    } else {
        fCrashPending = true;
        fDeferDisable = false;
        noteEvent("RECOVER fail rv=%d", rv);
        MTK_ERR("RECOVER fail rv=%d\n", rv);
    }
    fInReinit = false;
}

/* UNI BSS_INFO_UPDATE / UNI_BSS_INFO_PS (Linux mt7921_mcu_uni_bss_ps). */
int MtkMwx::
mcuUniBssPs(uint8_t ps_state)
{
    struct {
        uint8_t bss_idx, pad[3];
        struct {
            uint16_t tag, len;
            uint8_t ps_state, pad[3];
        } __attribute__((packed)) ps;
    } __attribute__((packed)) req;

    if (fHwType == MWX_HW_MT7925) {
        /* MT7925 BSS PS TLV not wired yet; keep station awake. */
        (void)ps_state;
        return 0;
    }
    uint32_t st = 0;
    int rv;

    memset(&req, 0, sizeof(req));
    req.bss_idx = 0;
    req.ps.tag = htole16(UNI_BSS_INFO_PS);
    req.ps.len = htole16((uint16_t)sizeof(req.ps));
    req.ps.ps_state = ps_state;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st);
    fBssPsStatus = rv != 0 ? 0xffffffffU : st;
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

/* UNI BSS_INFO_UPDATE / UNI_BSS_INFO_BCNFT (Linux mt7921_mcu_uni_bss_bcnft):
 * firmware beacon/TIM filter timing (beacon interval + DTIM period). */
int MtkMwx::
mcuUniBssBcnft(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    struct {
        uint8_t bss_idx, pad[3];
        struct {
            uint16_t tag, len;
            uint16_t bcn_interval;
            uint8_t dtim_period, pad;
        } __attribute__((packed)) bcnft;
    } __attribute__((packed)) req;
    uint32_t st = 0;
    uint16_t bcn = 100;
    uint8_t dtim = 1;
    int rv;

    (void)ic;
    if (ni != NULL) {
        if (ni->ni_intval != 0)
            bcn = ni->ni_intval;
        if (ni->ni_dtimperiod != 0)
            dtim = ni->ni_dtimperiod;
    }
    memset(&req, 0, sizeof(req));
    req.bss_idx = 0;
    req.bcnft.tag = htole16(UNI_BSS_INFO_BCNFT);
    req.bcnft.len = htole16((uint16_t)sizeof(req.bcnft));
    req.bcnft.bcn_interval = htole16(bcn);
    req.bcnft.dtim_period = dtim;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_BSS_INFO_UPDATE, &req, sizeof(req), &st);
    fBssBcnftStatus = rv != 0 ? 0xffffffffU : st;
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

static uint32_t
mtk_tx_rate_val(struct ieee80211com *ic, bool allow_ht)
{
    static const uint16_t hw_rates[12] = {
        (MT_PHY_TYPE_CCK << 8) | 0, (MT_PHY_TYPE_CCK << 8) | 1,
        (MT_PHY_TYPE_CCK << 8) | 2, (MT_PHY_TYPE_CCK << 8) | 3,
        (MT_PHY_TYPE_OFDM << 8) | 11, (MT_PHY_TYPE_OFDM << 8) | 15,
        (MT_PHY_TYPE_OFDM << 8) | 10, (MT_PHY_TYPE_OFDM << 8) | 14,
        (MT_PHY_TYPE_OFDM << 8) | 9, (MT_PHY_TYPE_OFDM << 8) | 13,
        (MT_PHY_TYPE_OFDM << 8) | 8, (MT_PHY_TYPE_OFDM << 8) | 12
    };
    static const int lad[6] = { 11, 10, 9, 8, 6, 4 };
    int pos = 0;
    int idx = 11;
    int rssi_dbm = -100;
    uint32_t hv, mode;
    MtkMwx *self = (ic != NULL) ? (MtkMwx *)ic->ic_softc : NULL;
    uint32_t lvl = self != NULL ? self->txRateLevel() : 0;

    if (ic != NULL && ic->ic_bss != NULL && ic->ic_bss->ni_chan != NULL &&
        IEEE80211_IS_CHAN_2GHZ(ic->ic_bss->ni_chan)) {
        idx = 3;    /* 2G CCK 11 Mbps */
    } else if (ic != NULL && ic->ic_bss != NULL) {
        if (self != NULL && self->txRssiDbm() < 0 && self->txRssiDbm() > -100)
            rssi_dbm = self->txRssiDbm();
        else
            rssi_dbm = (int)ic->ic_bss->ni_rssi + MTK_MIN_DBM;
        if (allow_ht && (ic->ic_bss->ni_flags & IEEE80211_NODE_HT) &&
            IEEE80211_IS_CHAN_5GHZ(ic->ic_bss->ni_chan)) {
            int mcs = 1;
            if (rssi_dbm >= -60)
                mcs = 4;
            else if (rssi_dbm >= -68)
                mcs = 2;
            else
                mcs = 1;
            return ((MT_PHY_TYPE_HT << MT_TX_RATE_MODE_SHIFT) & MT_TX_RATE_MODE_MASK) |
                   ((uint32_t)mcs & MT_TX_RATE_IDX_MASK);
        }
        /* Conservative legacy OFDM ladder by smoothed RSSI (dBm):
         * 54/48/36/24/12/6 Mbps, then adaptive backoff level. */
        if (rssi_dbm >= -55)
            pos = 0;
        else if (rssi_dbm >= -60)
            pos = 1;
        else if (rssi_dbm >= -65)
            pos = 2;
        else if (rssi_dbm >= -70)
            pos = 3;
        else if (rssi_dbm >= -76)
            pos = 4;
        else
            pos = 5;
        pos += (int)lvl;
        if (pos > 5)
            pos = 5;
        idx = lad[pos];
    }
    hv = hw_rates[idx];
    mode = (hv >> 8) << MT_TX_RATE_MODE_SHIFT;
    return (hv & MT_TX_RATE_IDX_MASK) | (mode & MT_TX_RATE_MODE_MASK);
}

/* Classify an EAPOL-Key frame (LLC/SNAP pointer, remaining bytes) as
 * 1..4 (4-way msg1..msg4), 0 if not EAPOL-Key. */
static int
mtk_eapol_kind(const uint8_t *p, uint32_t avail)
{
    uint16_t info;
    int mic, ack, sec;

    if (p == NULL || avail < 15)
        return 0;
    if (!(p[0] == 0xaa && p[1] == 0xaa && p[2] == 0x03 &&
          p[6] == 0x88 && p[7] == 0x8e))
        return 0;
    info = (uint16_t)(((uint16_t)p[13] << 8) | p[14]);
    mic = (info & 0x0100) != 0;     /* EAPOL_KEY_KEYMIC */
    sec = (info & 0x0200) != 0;     /* EAPOL_KEY_SECURE */
    ack = (info & 0x0080) != 0;     /* EAPOL_KEY_KEYACK */
    if (ack && !mic)
        return 1;
    if (!ack && mic && !sec)
        return 2;
    if (ack && mic)
        return 3;
    if (!ack && mic && sec)
        return 4;
    return 0;
}

int MtkMwx::
mwxTxFrame(struct ieee80211com *ic, mbuf_t m, struct ieee80211_node *ni)
{
    struct mtk_txwi_hdr *tx;
    struct mtk_mwx_desc *d;
    struct ieee80211_frame *wh;
    MwxDmaBuf *b;
    size_t flen, size;
    uint32_t idx, rate, v0, v1, v2, v3, v5, v6, v7, used;
    uint16_t pid;
    uint8_t type_raw, type, subtype, hdrlen, q_idx = 3;
    uint8_t tx_tid = 0;
    uint8_t fc0, fc1;
    int multicast;
    bool use_hw_ra;
    const size_t kSlotBuf = 2560;

    (void)ni;
    if (ic == NULL || m == NULL || !fDmaInited || fDmaTx.desc.vaddr == NULL ||
        fTxSlots == NULL)
        return EIO;
    flen = (size_t)mbuf_pkthdr_len(m);
    if (flen == 0)
        flen = (size_t)mbuf_len(m);
    if (flen < 10 || flen > 2304)
        return EINVAL;
    size = sizeof(struct mtk_txwi_hdr) + flen;
    if (size > kSlotBuf)
        return EINVAL;

    /* P5 async TX: reclaim already-consumed slots, then queue this frame
     * without waiting for the hardware. One persistent DMA buffer per ring
     * slot avoids IODMACommand allocation per packet. */
    txDataReclaim();
    used = (fDmaTx.prod + fDmaTx.count - fDmaTx.cons) % fDmaTx.count;
    if (used >= fDmaTx.count - 2) {
        int w;
        for (w = 0; w < 100; w++) {
            IODelay(100);
            txDataReclaim();
            used = (fDmaTx.prod + fDmaTx.count - fDmaTx.cons) % fDmaTx.count;
            if (used < fDmaTx.count - 2)
                break;
        }
        if (used >= fDmaTx.count - 2) {
            fTxFail++;
            return EBUSY;
        }
    }
    idx = fDmaTx.prod;
    b = &fTxSlots[idx];
    if (b->vaddr == NULL) {
        if (!dmaAlloc(b, kSlotBuf, 16)) {
            fTxFail++;
            return ENOMEM;
        }
    }
    if ((size_t)mbuf_len(m) == flen && mbuf_data(m) != NULL)
        memcpy((uint8_t *)b->vaddr + sizeof(struct mtk_txwi_hdr), mbuf_data(m), flen);
    else
        mbuf_copydata(m, 0, flen, (uint8_t *)b->vaddr + sizeof(struct mtk_txwi_hdr));

    wh = (struct ieee80211_frame *)((uint8_t *)b->vaddr + sizeof(struct mtk_txwi_hdr));
    fc0 = wh->i_fc[0];
    fc1 = wh->i_fc[1];
    type_raw = fc0 & IEEE80211_FC0_TYPE_MASK;
    type = type_raw >> IEEE80211_FC0_TYPE_SHIFT;
    subtype = (fc0 & IEEE80211_FC0_SUBTYPE_MASK) >> IEEE80211_FC0_SUBTYPE_SHIFT;
    multicast = IEEE80211_IS_MULTICAST(wh->i_addr1) ? 1 : 0;
    if (type == 0 && (subtype == 0 || subtype == 11)) {
        /* Keep last AUTH/ASSOC_REQ for join diagnostics (raw 802.11). */
        uint32_t n = flen < sizeof(fTxMgmtSnap) ? (uint32_t)flen : (uint32_t)sizeof(fTxMgmtSnap);
        fTxMgmtSnapLen = flen;
        memset(fTxMgmtSnap, 0, sizeof(fTxMgmtSnap));
        memcpy(fTxMgmtSnap, wh, n);
    }
    /* Linux mt76_connac2_mac_write_txwi uses WTBL hardware rate control for
     * unicast DATA (no FIX_RATE/HTC_VLD/BA_DISABLE); fixed-rate TX is only
     * for mgmt/ctrl/multicast/use-minrate.  We needed fixed rate during the
     * WPA2 handshake before STA state/WTBL params were complete; once keys
     * are installed, let hardware RA handle unicast data (including TCP
     * ACKs) to match Linux and test whether it removes the ~5ms TX delay. */
    use_hw_ra = (type_raw == IEEE80211_FC0_TYPE_DATA && !multicast &&
                 fKeyPairValid && fKeyGroupValid && !fTxForceFixed);
    if (type_raw == IEEE80211_FC0_TYPE_CTL)
        hdrlen = (uint8_t)sizeof(struct ieee80211_frame_min);
    else
        hdrlen = (uint8_t)ieee80211_get_hdrlen(wh);
    if (hdrlen == 0 || hdrlen > flen)
        return EINVAL;
    if (type_raw == IEEE80211_FC0_TYPE_DATA) {
        if (fc1 & IEEE80211_FC1_PROTECTED) {
            fTxProt++;
        } else if ((size_t)hdrlen + 15 <= flen) {
            int kind = mtk_eapol_kind((const uint8_t *)wh + hdrlen,
                                      (uint32_t)(flen - hdrlen));
            if (kind > 0) {
                fTxEapol++;
                fTxEapolKind[kind - 1]++;
                noteEvent("EAPOL tx k%u len=%u", (unsigned)kind,
                          (unsigned)flen);
            }
        }
    }

    pid = (uint16_t)(MT_PACKET_ID_FIRST + (++fTxSeq % 125));
    if ((fc0 & IEEE80211_FC0_SUBTYPE_MASK) == IEEE80211_FC0_SUBTYPE_QOS)
        tx_tid = (uint8_t)(*(const uint16_t *)((const uint8_t *)wh + 24) & 0x0f);
    bool addba_req = false;
    if (type_raw == IEEE80211_FC0_TYPE_MGT &&
        (fc0 & IEEE80211_FC0_SUBTYPE_MASK) == IEEE80211_FC0_SUBTYPE_ACTION &&
        flen >= (size_t)24 + 9) {
        const uint8_t *af = (const uint8_t *)wh + 24;
        if (af[0] == IEEE80211_CATEG_BA &&
            af[1] == IEEE80211_ACTION_ADDBA_REQ) {
            uint16_t pm = (uint16_t)(af[3] | ((uint16_t)af[4] << 8));
            tx_tid = (uint8_t)((pm >> 2) & 0x0f);
            addba_req = true;
        }
    }
    /* Linux mt76_connac2_mac_write_txwi maps the 802.11 AC to the LMAC queue
     * with q_idx = wmm_idx*4 + (3 - ac) (wmm_idx=0 here).  Previously we
     * hardcoded q_idx=3 (the OpenBSD placeholder), putting every BE data
     * frame (TCP ACKs/EAPOL) into the VO queue; use the WMM TID->AC mapping.
     * Non-data frames keep the existing q_idx=3 behaviour. */
    if (type_raw == IEEE80211_FC0_TYPE_DATA) {
        switch (tx_tid) {
        case 1:
        case 2:
            q_idx = 0;      /* AC_BK: 3 - 3 */
            break;
        case 4:
        case 5:
            q_idx = 2;      /* AC_VI: 3 - 1 */
            break;
        case 6:
        case 7:
            q_idx = 3;      /* AC_VO: 3 - 0 */
            break;
        default:
            q_idx = 1;      /* AC_BE: 3 - 2 (TID 0/3, non-QoS) */
            break;
        }
    }
    if (type_raw == IEEE80211_FC0_TYPE_DATA && fTxForceQidx >= 0)
        q_idx = (uint8_t)fTxForceQidx;
    if (fHwType == MWX_HW_MT7925) {
        /* P10-4a: MT7925 Connac3 TXWI (32B) + hardware TXP (32B) via
         * Mwx7925Txwi.h/Mwx7925Txp.h, mirroring WTLWireless txQueue/txMgmt
         * and mt7925-macos m3Tx.  Payload stays at +sizeof(mtk_txwi_hdr)
         * (64B), TXP ptr[0] points to it, descriptor covers 64B TXD+TXP. */
        struct Mwx7925TxwiParams tp;
        struct Mwx7925Txwi txwi;
        struct Mwx7925TxpSeg seg;
        uint8_t txhdr[MWX7925_TXWI_TXP_SIZE_BYTES];
        uint16_t token;
        bool wantStatus;
        uint8_t ac;

        memset(&tp, 0, sizeof(tp));
        tp.frame.data = (const uint8_t *)wh;
        tp.frame.len = (uint32_t)flen;
        tp.frame.fc = (uint16_t)fc0 | ((uint16_t)fc1 << 8);
        tp.frame.hdrLen = hdrlen;
        tp.frame.tid = tx_tid;
        tp.frame.seqCtrl = 0;
        tp.frame.multicast = multicast ? true : false;
        tp.frame.is8023 = false;
        tp.frame.staWme = false;
        tp.frame.useMinRate = !use_hw_ra;
        tp.frame.injected = false;
        tp.frame.robustMgmt = false;
        tp.wlanIdx = fTxWcid;
        tp.omacIdx = 0;
        tp.bandIdx = 0xff;          /* BAND_AUTO */
        tp.wmmIdx = 0;
        if (type_raw == IEEE80211_FC0_TYPE_DATA)
            ac = (uint8_t)(3u - (q_idx & 0x3u));
        else
            ac = 0;                 /* mgmt/ctrl -> q_idx 3 (VO) */
        tp.ac = ac;
        /* P10-4v: match the MT7922 TXS policy (mgmt/ctrl always, DATA
         * only while an ICMP ping is pending / forced) so ordinary small
         * DATA frames keep PID=0 and stay eligible for TX A-MPDU. */
        wantStatus = mwx7925TxwiWantStatus(
            type_raw == IEEE80211_FC0_TYPE_DATA, (uint32_t)flen,
            gMtkIcmp.pending != 0, fTxNoStatus != 0, fTxForceStatus != 0);
        tp.pid = wantStatus ? (uint8_t)pid : 0u;
        tp.psd = false;
        tp.deauthOnAc = false;
        tp.beacon = false;
        tp.inbandDisc = false;
        tp.nanVif = false;
        tp.noAck = false;
        tp.wcidAmsdu = false;
        tp.hasKey = fHwCrypto && ((fc1 & IEEE80211_FC1_PROTECTED) != 0);
        tp.keyAesCmac = false;
        tp.vifPresent = true;
        tp.vifMld = false;
        tp.mcastRatesIdx = 0;
        tp.beaconRatesIdx = 0;
        tp.basicRatesIdx = (uint8_t)(MWX7925_TXWI_BASIC_RATES_TBL + 4u);
        tp.isMmio = true;
        tp.isMt7928 = false;
        if (!mwx7925TxwiBuild(&tp, &txwi))
            return EINVAL;
        token = (uint16_t)((++fTxSeq) & 0x7fff);
        if (token == 0)
            token = 1;
        seg.addr = (uint64_t)b->paddr + sizeof(struct mtk_txwi_hdr);
        seg.len = (uint32_t)flen;
        if (!mwx7925TxwiTxpPack(&txwi, token, &seg, 1, txhdr))
            return EINVAL;
        memcpy(b->vaddr, txhdr, sizeof(txhdr));
        __sync_synchronize();
        d = (struct mtk_mwx_desc *)fDmaTx.desc.vaddr;
        d[idx].buf0 = (uint32_t)b->paddr;
        d[idx].buf1 = 0;
        d[idx].info = 0;
        d[idx].ctrl = htole32(MT_DMA_CTL_SD_LEN0((uint32_t)sizeof(struct mtk_txwi_hdr)) |
                              MT_DMA_CTL_LAST_SEC0);
        __sync_synchronize();
        fDmaTx.prod = (idx + 1) % fDmaTx.count;
        regWrite(fDmaTx.regbase + MT_DMA_CPU_IDX, fDmaTx.prod);
#ifdef MTK_DIAG
        fTxSubmitTick[pid & 0x7f] = mach_absolute_time();
#endif
        fTxFrames++;
        fTxOk++;
        if (type_raw == IEEE80211_FC0_TYPE_DATA) {
            fTxData++;
#ifdef AIRPORT_WCL
            if (fIc != NULL &&
                !((fc0 & IEEE80211_FC0_SUBTYPE_MASK) &
                  IEEE80211_FC0_SUBTYPE_NODATA))
                ++fIc->ic_wcl_tx_packets[ieee80211_wcl_ac(tx_tid)];
#endif
        } else {
            fTxMgmt++;
        }
        fTxBytes += (uint32_t)flen;
        fTxLastLen = (uint32_t)flen;
        fTxLastRate = (tp.frame.useMinRate || multicast ||
                       type_raw != IEEE80211_FC0_TYPE_DATA) ? 18u : 0u;
        fTxLastFc[0] = fc0;
        fTxLastFc[1] = fc1;
        fTxLastPid = pid;
        return 0;
    }
    v0 = ((uint32_t)(flen + MT_TXD_SIZE) & MT_TXD0_TX_BYTES_MASK) |
         ((fExpPktFmt >= 0) ? ((uint32_t)fExpPktFmt << 23) : MT_TX_TYPE_CT) |
         MT_TXD0_Q_IDX(q_idx);
    /* Hardware CCMP TX: group-addressed frames must use the BSS WTBL entry
     * (wcid 19) which holds the group key; unicast uses the station wcid. */
    uint8_t tx_wcid = multicast ? (uint8_t)MWX_WTBL_RESERVED : fTxWcid;
    v1 = MT_TXD1_LONG_FORMAT | (tx_wcid & MT_TXD1_WLAN_IDX_MASK) |
         MT_HDR_FORMAT_802_11 | MT_TXD1_HDR_INFO(hdrlen / 2) |
         MT_TXD1_TID(tx_tid);
    v2 = MT_TXD2_FRAME_TYPE(type) | MT_TXD2_SUB_TYPE(subtype);
    if (multicast)
        v2 |= MT_TXD2_MULTICAST;
    v3 = 15u << MT_TXD3_REM_TX_COUNT_SHIFT;
    if (fHwCrypto && (fc1 & IEEE80211_FC1_PROTECTED))
        v3 |= MT_TXD3_PROTECT_FRAME;
    if (fExpNoAck)
        v3 |= MT_TXD3_NO_ACK;
    if (use_hw_ra) {
        /* Hardware/WTBL rate adaptation (Linux default for unicast data).
         * Once the TX BA originator session is established (fTxBaActive),
         * drop BA_DISABLE so the MAC can aggregate queued frames (TCP ACKs)
         * into A-MPDU; otherwise tell firmware not to hold/aggregate. */
        if (!fExpNoBaDis && !(tx_tid < 8 && fTxBaActive[tx_tid]))
            v3 |= MT_TXD3_BA_DISABLE;
        rate = 0;
        v6 = 0;
    } else {
        v3 |= MT_TXD3_BA_DISABLE;
        v2 |= MT_TXD2_FIX_RATE | MT_TXD2_HTC_VLD;
        /* Legacy fixed rate for mgmt/ctrl/multicast and pre-key data. */
        rate = mtk_tx_rate_val(ic, false);
        v6 = MT_TXD6_FIXED_BW |
             ((rate << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK);
    }
    /* P5: no TX_STATUS_HOST -> stop firmware TXS flood on the MCU RX ring;
     * DMA_IDX tells us when the descriptor is consumed. */
    v5 = ((uint32_t)pid & MT_TXD5_PID);
    if (addba_req)
        v5 |= MT_TXD5_ADD_BA;
    /* P5 diagnostic: request TXS only for small non-data frames (mgmt) or
     * while an ICMP ping is pending.  Requesting TXS for every small DATA
     * frame meant every uplink TCP ACK (78B) made firmware post a TXS
     * record to the MCU ring, adding per-ACK PCIe/MCU traffic. */
    if (flen <= 200 &&
        (type_raw != IEEE80211_FC0_TYPE_DATA ||
         (gMtkIcmp.pending && !fTxNoStatus) || fTxForceStatus))
        v5 |= MT_TXD5_TX_STATUS_HOST;
    v7 = MT_TXD7_TYPE(type) | MT_TXD7_SUB_TYPE(subtype);

    tx = (struct mtk_txwi_hdr *)b->vaddr;
    tx->txwi[0] = htole32(v0);
    tx->txwi[1] = htole32(v1);
    tx->txwi[2] = htole32(v2);
    tx->txwi[3] = htole32(v3);
    tx->txwi[4] = 0;
    tx->txwi[5] = htole32(v5);
    tx->txwi[6] = htole32(v6);
    tx->txwi[7] = htole32(v7);
    tx->msdu_id[0] = htole16((uint16_t)(pid | MT_MSDU_ID_VALID));
    tx->ptr[0].buf0 = htole32((uint32_t)(b->paddr + sizeof(struct mtk_txwi_hdr)));
    tx->ptr[0].len0 = htole16((uint16_t)(flen | MT_TXD_LEN_LAST));
    tx->ptr[0].len1 = 0;
    tx->ptr[0].buf1 = 0;
    __sync_synchronize();

    d = (struct mtk_mwx_desc *)fDmaTx.desc.vaddr;
    d[idx].buf0 = (uint32_t)b->paddr;
    d[idx].buf1 = 0;
    d[idx].info = 0;
    d[idx].ctrl = htole32(MT_DMA_CTL_SD_LEN0((uint32_t)sizeof(struct mtk_txwi_hdr)) |
                          MT_DMA_CTL_LAST_SEC0);
    __sync_synchronize();
    fDmaTx.prod = (idx + 1) % fDmaTx.count;
    {
        uint32_t pre_dma = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DMA_IDX) % fDmaTx.count;
        bool ping_probe = (type_raw == IEEE80211_FC0_TYPE_DATA &&
                           gMtkIcmp.pending && gMtkIcmp.req_tick != 0 &&
                           gMtkIcmp.icmp_dma_us < 0 && !fTxForceStatus);
        bool burst_probe = fTxForceStatus;
        regWrite(MT_TX_DATA_RING_BASE + MT_DMA_CPU_IDX, fDmaTx.prod);
        if (ping_probe || burst_probe) {
            /* Measure WFDMA descriptor-fetch latency: spin reading DMA_IDX
             * until the hardware consumes this descriptor (20us resolution,
             * max 6ms).  Isolates WFDMA fetch vs MAC/firmware TX delay. */
            uint64_t kick = mach_absolute_time();
            int first = -1, done = 6000;
            uint32_t cur = pre_dma;
            for (int t = 0; t < 300; t++) {
                cur = regRead(MT_TX_DATA_RING_BASE + MT_DMA_DMA_IDX) % fDmaTx.count;
                if (cur != pre_dma && first < 0)
                    first = t * 20;
                if (cur == fDmaTx.prod) {
                    done = t * 20;
                    break;
                }
                IODelay(20);
            }
            if (ping_probe) {
                gMtkIcmp.icmp_kick_us = (int32_t)((kick - gMtkIcmp.req_tick) / 1000ULL);
                gMtkIcmp.icmp_dma_us = done;
                gMtkIcmp.icmp_dma_first_us = first;
            }
            if (burst_probe) {
                fBurstDmaUs = (uint32_t)done;
            }
        }
    }
#ifdef MTK_DIAG
    fTxSubmitTick[pid & 0x7f] = mach_absolute_time();
#endif

    fTxFrames++;
    fTxOk++;
    if (type_raw == IEEE80211_FC0_TYPE_DATA) {
        fTxData++;
#ifdef AIRPORT_WCL
        if (fIc != NULL &&
            !((fc0 & IEEE80211_FC0_SUBTYPE_MASK) &
              IEEE80211_FC0_SUBTYPE_NODATA))
            ++fIc->ic_wcl_tx_packets[ieee80211_wcl_ac(tx_tid)];
#endif
    } else {
        fTxMgmt++;
    }
    fTxBytes += (uint32_t)flen;
    fTxLastLen = (uint32_t)flen;
    fTxLastRate = rate;
    fTxLastFc[0] = fc0;
    fTxLastFc[1] = fc1;
    fTxLastPid = pid;
    /* P5: no hwProp/setProperty here - it was called per TX frame and
     * dominated the TX/RX loop latency. Reported once per second instead. */
    return 0;
}

void MtkMwx::
startTx(struct _ifnet *ifp)
{
    struct ieee80211com *ic;
    struct ieee80211_node *ni;
    mbuf_t m;
    int guard = 0, rv;

    if (ifp == NULL)
        return;
    if (__sync_lock_test_and_set(&fTxInProgress, 1))
        fTxRaceCount++;
    if (fTxLock != NULL)
        IOLockLock(fTxLock);
    ic = (struct ieee80211com *)ifp;
    for (;;) {
        if (++guard > 64)
            break;
        m = mq_dequeue(&ic->ic_mgtq);
        if (m != NULL) {
            ni = (struct ieee80211_node *)mbuf_pkthdr_rcvif(m);
            rv = mwxTxFrame(ic, m, ni);
            if (ni != NULL)
                ieee80211_release_node(ic, ni);
            mbuf_freem(m);
            if (rv != 0 && ifp->netStat != NULL)
                ifp->netStat->outputErrors++;
            continue;
        }
        if (ic->ic_state != IEEE80211_S_RUN ||
            (ic->ic_xflags & IEEE80211_F_TX_MGMT_ONLY))
            break;
        m = ifq_dequeue(&ifp->if_snd);
        if (m == NULL)
            break;
        fTxForceFixed = false;
        fTxNoStatus = false;
        fTxForceStatus = false;
        fTxForceQidx = -1;
        fBurstDmaUs = 0xffffffffU;
        if (mbuf_len(m) < sizeof(struct ether_header) &&
            mbuf_pullup(&m, sizeof(struct ether_header)) != 0) {
            if (ifp->netStat != NULL)
                ifp->netStat->outputErrors++;
            continue;
        }
        {
            size_t mlen = mbuf_pkthdr_len(m);
            if (mlen < 14)
                mlen = mbuf_len(m);
            if (mlen >= 14) {
                const uint8_t *dp = NULL;
                uint8_t tmp[2048];
                if (mbuf_len(m) >= mlen && mbuf_data(m) != NULL) {
                    dp = (const uint8_t *)mbuf_data(m);
                } else if (mlen <= 2048 && mbuf_copydata(m, 0, mlen, tmp) == 0) {
                    dp = tmp;
                }
                if (dp != NULL) {
#ifdef MTK_DIAG
                    mtk_tcp_diag_tx_pkt(dp, mlen);
#endif
                    if (mtk_icmp_diag_is_req_pkt(dp, mlen)) {
                        fTxForceFixed = false;  /* fixed-rate ping experiment done */
                        fTxPingSeq++;
                        fTxNoStatus = (fTxPingSeq & 1) != 0;
                        gMtkIcmp.req_status = fTxNoStatus ? 0 : 1;
                        gMtkIcmp.req_tick = mach_absolute_time();
                        gMtkIcmp.txdone_tick = 0;
                        gMtkIcmp.pending = 1;
                        gMtkIcmp.req_len = (uint32_t)mlen;
                        gMtkIcmp.req_own_bcn_count = gMtkIcmp.own_bcn_count;
                        gMtkIcmp.req_own_tim_count = gMtkIcmp.own_bcn_tim_count;
                        gMtkIcmp.hw_have_txs = 0;
                        gMtkIcmp.hw_have_rx = 0;
                        gMtkIcmp.txs_hw_ts = 0;
                        gMtkIcmp.reply_hw_ts = 0;
                        gMtkIcmp.icmp_kick_us = -1;
                        gMtkIcmp.icmp_dma_us = -1;
                        gMtkIcmp.icmp_dma_first_us = -1;
                    }
#ifdef MTK_DIAG
                    else if (mlen >= 46 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'B' && dp[45] == 'X') {
                        /* UDP marker burst: force TX_STATUS_HOST so we can
                         * compare TXS hw timestamps of back-to-back frames.
                         * Payload byte 4 ('0'..'3') optionally forces q_idx;
                         * 'a'..'d' force the special LMAC queues
                         * ALTX0(0x10)/BMC0(0x11)/BCN0(0x12)/PSMP0(0x13). */
                        fTxForceStatus = true;
                        if (mlen >= 47 && dp[46] >= '0' && dp[46] <= '3')
                            fTxForceQidx = dp[46] - '0';
                        else if (mlen >= 47 && dp[46] >= 'a' && dp[46] <= 'd')
                            fTxForceQidx = 0x10 + (dp[46] - 'a');
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
                    } else if (mlen >= 46 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'A' && dp[45] == 'P') {
                        /* MTAP: request AWDL peer teardown (remove path test) */
                        fAwdlPeerRemoveReq = 1;
#endif
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'E' && dp[45] == 'D') {
                        /* MTED<c>: request EDCA experiment profile in pollRx */
                        uint8_t c = dp[46];
                        if (c >= '0' && c <= '9')
                            fEdcaReqProfile = c - '0';
                        else if (c == 'a')
                            fEdcaReqProfile = 10;
                        else if (c == 'b')
                            fEdcaReqProfile = 11;
                        else if (c == 'c')
                            fEdcaReqProfile = 12;
                        else if (c == 'd')
                            fEdcaReqProfile = 13;
                        else if (c == 'e')
                            fEdcaReqProfile = 14;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'H' && dp[45] == 'W') {
                        /* MTHW<0|1|2|?> runtime hardware-CCMP A/B toggle
                         * (default software CCMP).  '1' re-associates with
                         * DCR0 offload bits set, '2' with default DCR0, and
                         * auto-reverts after 60s; '0' restores SWCCMP. */
                        uint8_t c = dp[46];
                        if (c == '?')
                            fHwCryptoReq = 2;
                        else if (c == '0')
                            fHwCryptoReq = 0;
                        else if (c == '1')
                            fHwCryptoReq = 1;
                        else if (c == '2')
                            fHwCryptoReq = 3;
                        else if (c == '3')
                            fHwCryptoReq = 4;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'C' && dp[45] == 'D') {
                        /* MTCD: inject a simulated firmware-crash trigger to
                         * exercise the RECOVER path on real hardware. */
                        if (fFwLoaded && fDmaInited && !fInReinit &&
                            !fCrashPending) {
                            fCrashPending = true;
                            fCrashReason = 9;
                            noteEvent("MTCD test st=%u",
                                      fIc ? (unsigned)fIc->ic_state : 9u);
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'X' && dp[45] == 'D') {
                        /* MTXD<0|1>: capture last protected DATA frame
                         * descriptor in SW CCMP mode (baseline compare). */
                        fRxProtDbgAll = (dp[46] == '1');
                        fRxProtDbgN = 0;
                        fRxProtDbgOff = fRxProtDbgLen = 0;
                        fRxProtDbgRawN = fRxProtDbgFrN = 0;
                        hwProp("MtkRxProtDbgAll",
                               fRxProtDbgAll ? "on" : "off");
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'T' && dp[45] == 'M') {
                        /* MTTM<c>: request TMAC timing experiment in pollRx */
                        uint8_t c = dp[46];
                        if (c == '1')
                            fTmacReq = 1;
                        else if (c == '2')
                            fTmacReq = 20;
                        else if (c == '9')
                            fTmacReq = 9;
                        else if (c == '3')
                            fTmacReq = 200;
                        else if (c == 'c')
                            fTmacReq = 100;
                        else if (c == 'r')
                            fTmacReq = 101;
                        else if (c == 's') {
                            /* status/log only: re-apply standard timing */
                            fTmacReq = 9;
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'P' && dp[45] == 'M') {
                        /* MTPM<c>: deep-sleep / PS-profile experiment:
                         * 0=KeepFullPwr1(DS off) 1=KeepFullPwr0(DS on)
                         * 2=PS profile dynamic(2) 3=PS profile awake(0)
                         * 4=both off */
                        uint8_t c = dp[46];
                        if (c >= '0' && c <= '4')
                            fPmReq = c - '0';
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'L' && dp[45] == 'V') {
                        /* MTLV: run shutdownLeave() on a thread_call thread
                         * so the leave ACK (SHUTDOWN dis/dea TXS) can be
                         * confirmed before an experiment reboot. */
                        noteEvent("MTLV req st=%u",
                                  (unsigned)(fIc ? fIc->ic_state : 99u));
                        if (fShutdownLeaveCall == NULL)
                            fShutdownLeaveCall =
                                thread_call_allocate(mtkShutdownLeaveThread,
                                                     (thread_call_param_t)this);
                        if (fShutdownLeaveCall != NULL)
                            thread_call_enter(fShutdownLeaveCall);
                        else
                            noteEvent("MTLV alloc fail");
                    } else if (mlen >= 58 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'B' && dp[45] == 'P') {
                        /* MTBP<12hex>: pin AP BSSID for selection (all zeros
                         * clears); used for fixed-BSSID testing. */
                        uint8_t mac[6];
                        int hi, ok = 1;
                        for (hi = 0; hi < 6; hi++)
                            mac[hi] = 0;
                        for (hi = 0; hi < 12; hi++) {
                            int h = dp[46 + hi];
                            if (h >= '0' && h <= '9') h -= '0';
                            else if (h >= 'a' && h <= 'f') h = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') h = h - 'A' + 10;
                            else { ok = 0; break; }
                            if ((hi & 1) == 0) mac[hi >> 1] = (uint8_t)(h << 4);
                            else mac[hi >> 1] |= (uint8_t)h;
                        }
                        if (ok) {
                            memcpy(fBssidPinReq, mac, sizeof(fBssidPinReq));
                            fBssidPinReqFlag = 1;
                            /* Optional trailing 'b' selects the roaming
                             * background-scan path (tests switch_bss). */
                            fBssidPinBgReq = (mlen >= 59 &&
                                (dp[58] == 'b' || dp[58] == 'B')) ? 1 : 0;
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'N' && dp[45] == 'A') {
                        uint8_t c = dp[46];
                        if (c == '0' || c == '1')
                            fExpNoAck = c - '0';
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'B' && dp[45] == 'D') {
                        uint8_t c = dp[46];
                        if (c == '0' || c == '1')
                            fExpNoBaDis = c - '0';
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'P' && dp[45] == 'F') {
                        uint8_t c = dp[46];
                        /* PKT_FMT!=CT (SF/CMD) wedged WFDMA TX + MCU on
                         * 2026-12-24; keep CT only, accept 'x' as reset. */
                        if (c == 'x')
                            fExpPktFmt = -1;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'D' && dp[45] == 'B') {
                        uint8_t c = dp[46];
                        if (c >= '1' && c <= '4')
                            fDbgReq = c - '0';
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'D' && dp[45] == 'M') {
                        /* MTDM<c>: WFDMA DMASHDL experiment (Linux clears
                         * EXT0 bit6 + sets SW_CONTROL BYPASS in dma_disable;
                         * our WFSYS reset after that may have wiped it):
                         * '0'=apply both, '1'=restore saved,
                         * '2'=clear EXT0 bit6 only, '3'=set BYPASS only */
                        uint8_t c = dp[46];
                        if (c == '0') fDbgReq = 29;
                        else if (c == '1') fDbgReq = 30;
                        else if (c == '2') fDbgReq = 31;
                        else if (c == '3') fDbgReq = 32;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'A' && dp[45] == 'M') {
                        /* MTAM<c>: vendor ARB_AC_MODE (0x820e315c) experiment:
                         * '?'=read only, '0'=write 0 (PPDU_ENABLE),
                         * '1'=write 0xffff (PPDU_DISABLE), 'r'=restore saved.
                         * Auto-reverts after 15s via pollRx timer. */
                        uint8_t c = dp[46];
                        if (c == '?') fDbgReq = 33;
                        else if (c == '0') fDbgReq = 34;
                        else if (c == '1') fDbgReq = 35;
                        else if (c == 'r') fDbgReq = 36;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'G' && dp[45] == 'C') {
                        /* MTGC<c>: WFDMA CSR_DISP_BASE_PTR_CHAIN_EN experiment:
                         * '?'=read, '0'=clear bit15 + rewrite manual prefetch,
                         * '1'=set bit15 + rewrite prefetch, 'r'=restore.
                         * Auto-reverts after 15s via pollRx timer. */
                        uint8_t c = dp[46];
                        if (c == '?') fDbgReq = 37;
                        else if (c == '0') fDbgReq = 38;
                        else if (c == '1') fDbgReq = 39;
                        else if (c == 'r') fDbgReq = 40;
                    } else if (mlen >= 54 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'D') {
                        /* MTRD<8hex>: single register read diagnostic. */
                        uint32_t a = 0;
                        int hi, ok = 1;
                        for (hi = 0; hi < 8; hi++) {
                            int h = dp[46 + hi];
                            if (h >= '0' && h <= '9') h -= '0';
                            else if (h >= 'a' && h <= 'f') h = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') h = h - 'A' + 10;
                            else { ok = 0; break; }
                            a = (a << 4) | (uint32_t)h;
                        }
                        if (ok) {
                            fRegAddr = a;
                            fRegCount = 1;
                            fDbgReq = 41;
                        }
                    } else if (mlen >= 56 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'B') {
                        /* MTRB<8hex><2hex>: block register read diagnostic. */
                        uint32_t a = 0;
                        int hi, ok = 1;
                        for (hi = 0; hi < 8; hi++) {
                            int h = dp[46 + hi];
                            if (h >= '0' && h <= '9') h -= '0';
                            else if (h >= 'a' && h <= 'f') h = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') h = h - 'A' + 10;
                            else { ok = 0; break; }
                            a = (a << 4) | (uint32_t)h;
                        }
                        int cnt = 0;
                        if (ok) {
                            int h0 = dp[54], h1 = dp[55];
                            if (h0 >= '0' && h0 <= '9') h0 -= '0';
                            else if (h0 >= 'a' && h0 <= 'f') h0 = h0 - 'a' + 10;
                            else if (h0 >= 'A' && h0 <= 'F') h0 = h0 - 'A' + 10;
                            else ok = 0;
                            if (h1 >= '0' && h1 <= '9') h1 -= '0';
                            else if (h1 >= 'a' && h1 <= 'f') h1 = h1 - 'a' + 10;
                            else if (h1 >= 'A' && h1 <= 'F') h1 = h1 - 'A' + 10;
                            else ok = 0;
                            if (ok) cnt = (h0 << 4) | h1;
                        }
                        if (ok && cnt >= 1 && cnt <= 32) {
                            fRegAddr = a;
                            fRegCount = (uint32_t)cnt;
                            fDbgReq = 42;
                        }
                    } else if (mlen >= 62 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'W') {
                        /* MTRW<8hex><8hex>: write one MAC register (safe
                         * LMAC blocks only) with 8s auto-revert. */
                        uint32_t a = 0, v = 0;
                        int hi, ok = 1;
                        for (hi = 0; hi < 8; hi++) {
                            int h = dp[46 + hi];
                            if (h >= '0' && h <= '9') h -= '0';
                            else if (h >= 'a' && h <= 'f') h = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') h = h - 'A' + 10;
                            else { ok = 0; break; }
                            a = (a << 4) | (uint32_t)h;
                        }
                        if (ok) {
                            for (hi = 0; hi < 8; hi++) {
                                int h = dp[54 + hi];
                                if (h >= '0' && h <= '9') h -= '0';
                                else if (h >= 'a' && h <= 'f') h = h - 'a' + 10;
                                else if (h >= 'A' && h <= 'F') h = h - 'A' + 10;
                                else { ok = 0; break; }
                                v = (v << 4) | (uint32_t)h;
                            }
                        }
                        if (ok) {
                            fRegAddr = a;
                            fRegWrVal = v;
                            fDbgReq = 43;
                        }
                    } else if (mlen >= 46 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'M') {
                        /* MTRM: force a net80211 roaming background scan
                         * from S_RUN (clears bgscan cooldown/disable flag). */
                        fRoamReq = 1;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'R') {
                        /* MTRR: restore register written by last MTRW. */
                        fDbgReq = 44;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'I' && dp[45] == 'F') {
                        /* MTIF<c>: set BSS IFS_TIME slot_time override and
                         * trigger a normal re-association so the override is
                         * sent as part of the usual add-dev/update-BSS flow
                         * (NOT a mid-session BSS_INFO_UPDATE, which crashed
                         * firmware cd=1387 on 2026-12-24).
                         * 'a'=20, 'b'=100, 'c'=255, 'x'=default 9. */
                        uint8_t c = dp[46];
                        if (c == 'a') { fBssSlotOverride = 20; fTmacReq = 120; }
                        else if (c == 'b') { fBssSlotOverride = 100; fTmacReq = 120; }
                        else if (c == 'c') { fBssSlotOverride = 255; fTmacReq = 120; }
                        else if (c == 'x') { fBssSlotOverride = -1; fTmacReq = 121; }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'P' && dp[45] == 'I') {
                        /* MTPI<c>: idle RX poll interval: 0=1ms(default),
                         * 1=500us, 2=250us, 3=125us */
                        static const int ip[4] = { 1000, 500, 250, 125 };
                        uint8_t c = dp[46];
                        if (c >= '0' && c <= '3') {
                            char pg2[48];
                            gMtkIdlePollUs = ip[c - '0'];
                            snprintf(pg2, sizeof(pg2), "idle_us=%d",
                                     gMtkIdlePollUs);
                            hwProp("MtkIdlePoll", pg2);
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'R' && dp[45] == 'P') {
                        /* MTRP<c>: max data frames processed per RX poll:
                         * 0/5=256(default), 1=16, 2=32, 3=64, 4=128 */
                        static const int rp[6] = { 256, 16, 32, 64, 128, 256 };
                        uint8_t c = dp[46];
                        if (c >= '0' && c <= '5') {
                            fRxPollMax = rp[c - '0'];
                            fRxBudgetChg = 1;
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'W' && dp[45] == 'R') {
                        /* MTWR<c>: safe TMAC/AGG register experiments with
                         * save/restore (mirrors mt7915 testmode safety):
                         * s=save, f=TFCR0=0, t=TCR0 bit25 clear,
                         * b=both, p=PCR0 protection clear, m=MRCR tweak,
                         * r=restore saved */
                        uint8_t c = dp[46];
                        if (c == 's') fDbgReq = 10;
                        else if (c == 'f') fDbgReq = 11;
                        else if (c == 't') fDbgReq = 12;
                        else if (c == 'b') fDbgReq = 13;
                        else if (c == 'p') fDbgReq = 14;
                        else if (c == 'm') fDbgReq = 15;
                        else if (c == 'c') fDbgReq = 16;
                        else if (c == 'w') fDbgReq = 17;
                        else if (c == 'n') fDbgReq = 18;
                        else if (c == 'o') fDbgReq = 19;
                        else if (c == 'u') fDbgReq = 20;
                        else if (c == 'e') fDbgReq = 21;
                        else if (c == 'g') fDbgReq = 22;
                        else if (c == 'h') fDbgReq = 23;
                        else if (c == 'i') fDbgReq = 24;
                        else if (c == 'x' || c == 'y') {
                            /* MTWRx<hhhh> / MTWRy<hhhh>: write explicit low16
                             * value (4 hex digits at dp[47..50]) into AWSCR
                             * AC1 (x) or AC3 (y), high16 kept from saved
                             * original; restored by MTWRr. */
                            if (mlen >= 51) {
                                uint32_t v = 0;
                                int ok = 1, k;
                                for (k = 0; k < 4; k++) {
                                    uint8_t h = dp[47 + k];
                                    uint32_t d;
                                    if (h >= '0' && h <= '9') d = h - '0';
                                    else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                                    else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                                    else { ok = 0; break; }
                                    v = (v << 4) | d;
                                }
                                if (ok) {
                                    fAwProbeVal = v;
                                    fDbgReq = (c == 'x') ? 25 : 26;
                                }
                            }
                        } else if (c == 'z' || c == 'v') {
                            /* MTWRz<hhhhhhhh> / MTWRv<hhhhhhhh>: write full
                             * 32-bit value (8 hex digits at dp[47..54]) to
                             * AWSCR AC1 (z) or AC3 (v) on the active band;
                             * restored by MTWRr. */
                            if (mlen >= 55) {
                                uint32_t v = 0;
                                int ok = 1, k;
                                for (k = 0; k < 8; k++) {
                                    uint8_t h = dp[47 + k];
                                    uint32_t d;
                                    if (h >= '0' && h <= '9') d = h - '0';
                                    else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                                    else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                                    else { ok = 0; break; }
                                    v = (v << 4) | d;
                                }
                                if (ok) {
                                    fAwProbeVal = v;
                                    fDbgReq = (c == 'z') ? 27 : 28;
                                }
                            }
                        }
                        else if (c == 'r') fDbgReq = 9;
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'B' && dp[45] == 'Z') {
                        /* MTBZ<c>: RX poll batch budget: 1=1,2=4,3=8,
                         * 4=16,5=32,6=64(default),7=128,8=256 */
                        static const int bz[9] = { 64, 1, 4, 8, 16, 32, 64, 128, 256 };
                        uint8_t c = dp[46];
                        if (c >= '1' && c <= '8') {
                            fRxBudget = bz[c - '0'];
                            fRxBudgetChg = 1;
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'A' && dp[45] == 'C') {
                        /* MTAC<c>: cross-poll RX batch accumulation:
                         * 0=off, 1=64/2ms, 2=128/2ms, 3=256/2ms,
                         * 4=256/4ms, 5=512/3ms, 6=96/1.5ms */
                        uint8_t c = dp[46];
                        int tgt = -1; uint32_t tmo = 0;
                        if (c == '0') { tgt = 0; tmo = 0; }
                        else if (c == '1') { tgt = 64; tmo = 2000; }
                        else if (c == '2') { tgt = 128; tmo = 2000; }
                        else if (c == '3') { tgt = 256; tmo = 2000; }
                        else if (c == '4') { tgt = 256; tmo = 4000; }
                        else if (c == '5') { tgt = 512; tmo = 3000; }
                        else if (c == '6') { tgt = 96; tmo = 1500; }
                        if (tgt >= 0) {
                            gRxAccumTarget = tgt;
                            gRxAccumTimeoutUs = tmo;
                            gRxAccumMaxBatch = 0;
                            gRxAccumFlushes = 0;
                            gRxAccumChg = 1;
                        }
                    } else if (mlen >= 47 && dp[12] == 0x08 && dp[13] == 0x00 &&
                               dp[23] == 17 &&
                               dp[36] == 0x27 && dp[37] == 0x0f &&
                               dp[42] == 'M' && dp[43] == 'T' &&
                               dp[44] == 'T' && dp[45] == 'B') {
                        /* MTTB<0|1>: toggle net80211 TX AMPDU capability to
                         * trigger ADDBA handshake + hardware TX BA setup */
                        uint8_t c = dp[46];
                        if (c == '1') {
                            fTxBaEnable = 1;
                            fTxBaPortSeen = 0;
                            ic->ic_caps |= IEEE80211_C_TX_AMPDU;
                            hwProp("MtkTxBaCap", "enabled");
                        } else if (c == '0') {
                            int t;
                            fTxBaEnable = 0;
                            ic->ic_caps &= ~IEEE80211_C_TX_AMPDU;
                            fTxBaPortSeen = 0;
                            for (t = 0; t < 8; t++) {
                                if (fTxBaActive[t])
                                    fTxBaStopReq[t] = 1;
                            }
                            /* Also reset net80211's TX BA state so a later
                             * MTTB1 (or reconnect) can re-trigger ADDBA. */
                            if (ic->ic_bss != NULL) {
                                for (t = 0; t < IEEE80211_NUM_TID; t++) {
                                    if (ic->ic_bss->ni_tx_ba[t].ba_state !=
                                        IEEE80211_BA_INIT)
                                        ic->ic_bss->ni_tx_ba[t].ba_state =
                                            IEEE80211_BA_INIT;
                                }
                            }
                            hwProp("MtkTxBaCap", "disabled");
                        }
                    }
#endif /* MTK_DIAG */
                }
            }
        }
        if ((m = ieee80211_encap(ifp, m, &ni)) == NULL) {
            fTxForceStatus = false;
            if (ifp->netStat != NULL)
                ifp->netStat->outputErrors++;
            continue;
        }
        {
            struct ieee80211_frame *whp = mtod(m, struct ieee80211_frame *);
            if (!fHwCrypto && (whp->i_fc[1] & IEEE80211_FC1_PROTECTED)) {
                struct ieee80211_key *k =
                    ieee80211_get_txkey(ic, whp, ni);
                if (k != NULL && (k->k_flags & IEEE80211_KEY_SWCRYPTO)) {
                    mbuf_t em = ieee80211_encrypt(ic, m, k);
                    if (em == NULL) {
                        if (ni != NULL)
                            ieee80211_release_node(ic, ni);
                        if (ifp->netStat != NULL)
                            ifp->netStat->outputErrors++;
                        continue;
                    }
                    m = em;     /* original m was consumed by encrypt */
                }
            }
        }
        if (fTxForceStatus)
            fBurstSubmitUs = (uint32_t)(mach_absolute_time() / 1000ULL);
        rv = mwxTxFrame(ic, m, ni);
        if (fTxForceStatus && rv == 0) {
            MtkBurstEntry *be = &gMtkBurst[gMtkBurstHead % MTK_BURST_N];
            be->submit_us = fBurstSubmitUs;
            be->txs_hw = 0;
            be->parse_us = 0;
            be->free_us = 0;
            be->dma_us = fBurstDmaUs;
            be->txdel = 0;
            be->free_rc = 0;
            be->pid = (uint16_t)(fTxLastPid & 0xff);
            be->done = 0;
            be->valid = 1;
            be->freed = 0;
            be->qidx = (int8_t)fTxForceQidx;
            gMtkBurstHead++;
        }
        fTxForceFixed = false;
        fTxNoStatus = false;
        fTxForceStatus = false;
        fTxForceQidx = -1;
        fBurstDmaUs = 0xffffffffU;
        if (rv == 0 && gMtkIcmp.pending && gMtkIcmp.req_tick != 0) {
            fPingTxPid = (uint16_t)fTxLastPid;
            gMtkIcmp.icmp_req_tsf_lo = readTsfLo();
        }
        if (ni != NULL)
            ieee80211_release_node(ic, ni);
        mbuf_freem(m);
        if (rv != 0) {
            if (ifp->netStat != NULL)
                ifp->netStat->outputErrors++;
        } else if (ifp->netStat != NULL) {
            ifp->netStat->outputPackets++;
        }
    }
    if (fTxLock != NULL)
        IOLockUnlock(fTxLock);
    __sync_lock_release(&fTxInProgress);
}

int MtkMwx::
mcuSetRtsThresh(uint32_t val, uint8_t band)
{
    struct {
        uint8_t prot_idx;
        uint8_t band;
        uint8_t rsv[2];
        uint32_t len_thresh;
        uint32_t pkt_thresh;
    } __attribute__((packed)) req;

    memset(&req, 0, sizeof(req));
    req.prot_idx = 1;
    req.band = band;
    req.len_thresh = htole32(val);
    req.pkt_thresh = htole32(0x2);
    return mcuSendWait(0x00003eed, &req, sizeof(req), NULL);
}

int MtkMwx::
mcuSetChannel(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    struct {
        uint8_t control_ch, center_ch, bw, tx_streams_num, rx_streams;
        uint8_t switch_reason, band_idx, center_ch2;
        uint16_t cac_case;
        uint8_t channel_band, rsv0;
        uint32_t outband_freq;
        uint8_t txpower_drop, ap_bw, ap_center_ch;
        uint8_t rsv1[57];
    } __attribute__((packed)) req;
    struct ieee80211_channel *chan;
    uint8_t nss = fNicNss ? fNicNss : 2;
    uint8_t chw;
    int rv;
    char dg[112];

    if (ic == NULL || ni == NULL || ni->ni_chan == NULL ||
        ni->ni_chan->ic_freq == 0)
        return EINVAL;
    chan = ni->ni_chan;
    if (fHwType == MWX_HW_MT7925) {
        struct Mwx7925BssChctxArgs ca;
        uint8_t cbuf[64];
        uint8_t ctrl = (uint8_t)ieee80211_mhz2ieee(chan->ic_freq, chan->ic_flags);
        uint8_t center = ctrl;
        uint8_t bw = MWX7925_BSS_BW_20MHZ;
        uint8_t band = IEEE80211_IS_CHAN_2GHZ(chan) ? 1 : 2;
        chw = ni->ni_chw;
        if (chw == IEEE80211_CHAN_WIDTH_160 && chan->ic_center_freq1 != 0) {
            center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1, chan->ic_flags);
            bw = MWX7925_BSS_BW_160MHZ;
        } else if (chw == IEEE80211_CHAN_WIDTH_80 && chan->ic_center_freq1 != 0) {
            center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1, chan->ic_flags);
            bw = MWX7925_BSS_BW_80MHZ;
        } else if (chw == IEEE80211_CHAN_WIDTH_40 && chan->ic_center_freq1 != 0) {
            center = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1, chan->ic_flags);
            bw = MWX7925_BSS_BW_40MHZ;
        }
        if (fCurChanValid && fCurChan == ctrl && fCurChanCenter == center &&
            fCurChanBw == bw) {
            snprintf(dg, sizeof(dg),
                     "ok ch=%u cc=%u bw=%u band=%u rv=0 (cached)",
                     (unsigned)ctrl, (unsigned)center, (unsigned)bw,
                     (unsigned)band);
            hwProp("MtkChanSet", dg);
            return 0;
        }
        memset(&ca, 0, sizeof(ca));
        ca.bssIdx = 0;
        ca.controlChannel = ctrl;
        ca.centerChan = center;
        ca.centerChan2 = 0;
        ca.bw = bw;
        ca.txStreams = nss;
        ca.rxStreams = nss;
        ca.htOpInfo = (bw != MWX7925_BSS_BW_20MHZ) ? 4 : 0;
        ca.band = band;
        memset(cbuf, 0, sizeof(cbuf));
        if (mwx7925BssBuildChctx(cbuf, sizeof(cbuf), &ca) < 0)
            return EINVAL;
        rv = mcuSendWait(MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE, cbuf,
                         MWX7925_BSS_CHCTX_REQ_SIZE, NULL);
        fCurChan = ctrl;
        if (rv == 0) {
            fCurChanCenter = center;
            fCurChanBw = bw;
            fCurChanValid = true;
        } else {
            fCurChanValid = false;
        }
        snprintf(dg, sizeof(dg), "%s ch=%u cc=%u bw=%u band=%u rv=%d",
                 rv == 0 ? "ok" : "unavailable", (unsigned)ctrl,
                 (unsigned)center, (unsigned)bw, (unsigned)band, rv);
        hwProp("MtkChanSet", dg);
        XYLog("%s: mt7925 chctx ch=%u cc=%u bw=%u band=%u rv=%d\n",
              __FUNCTION__, (unsigned)ctrl, (unsigned)center,
              (unsigned)bw, (unsigned)band, rv);
        return rv;
    }
    memset(&req, 0, sizeof(req));
    req.control_ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_freq, chan->ic_flags);
    req.center_ch = req.control_ch;
    req.bw = CMD_CBW_20MHZ;
    /* Channel width comes from the node's negotiated ni_chw (set by
     * ieee80211_ht_negotiate/vht_negotiate when the AssocResp arrives).
     * Before negotiation (S_AUTH) ni_chw is 0, so keep 20MHz; the S_RUN
     * handler re-sends CHANNEL_SWITCH once the width is final. */
    chw = ni->ni_chw;
    if (fHwType == MWX_HW_MT7922 &&
        chw == IEEE80211_CHAN_WIDTH_160 && chan->ic_center_freq1 != 0) {
        req.center_ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                    chan->ic_flags);
        req.bw = CMD_CBW_160MHZ;
    } else if (chw == IEEE80211_CHAN_WIDTH_80 && chan->ic_center_freq1 != 0) {
        req.center_ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                    chan->ic_flags);
        req.bw = CMD_CBW_80MHZ;
    } else if (chw == IEEE80211_CHAN_WIDTH_40 && chan->ic_center_freq1 != 0) {
        req.center_ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_center_freq1,
                                                    chan->ic_flags);
        req.bw = CMD_CBW_40MHZ;
    }
    req.tx_streams_num = nss;
    req.rx_streams = nss;
    req.switch_reason = CH_SWITCH_NORMAL;
    req.band_idx = 0;
    req.channel_band = IEEE80211_IS_CHAN_5GHZ(chan) ? 1 : 0;
    if (fCurChanValid && fCurChan == req.control_ch &&
        fCurChanCenter == req.center_ch && fCurChanBw == req.bw) {
        /* Already programmed (e.g. the pre-AUTH channel width set by
         * assocSetup): skip the redundant CHANNEL_SWITCH MCU command.  A
         * 20->80MHz switch takes ~150-200ms and right after ASSOC it can
         * drop the AP's first EAPOL M1, leading to DEAUTH reason 2 at ~3s. */
        snprintf(dg, sizeof(dg),
                 "ok ch=%u cc=%u bw=%u band=%u rv=0 (cached)",
                 (unsigned)req.control_ch, (unsigned)req.center_ch,
                 (unsigned)req.bw, (unsigned)req.channel_band);
        hwProp("MtkChanSet", dg);
        XYLog("%s: channel switch cached ch=%u cc=%u bw=%u band=%u\n",
              __FUNCTION__, (unsigned)req.control_ch, (unsigned)req.center_ch,
              (unsigned)req.bw, (unsigned)req.channel_band);
        return 0;
    }
    rv = mcuSendWait(MCU_EXT_CMD_CHANNEL_SWITCH, &req, sizeof(req), NULL);
    fCurChan = req.control_ch;
    if (rv == 0) {
        fCurChanCenter = req.center_ch;
        fCurChanBw = req.bw;
        fCurChanValid = true;
        macSetTiming(chan);
    } else {
        fCurChanValid = false;
    }
    snprintf(dg, sizeof(dg), "%s ch=%u cc=%u bw=%u band=%u rv=%d",
             rv == 0 ? "ok" : "unavailable", (unsigned)req.control_ch,
             (unsigned)req.center_ch, (unsigned)req.bw,
             (unsigned)req.channel_band, rv);
    hwProp("MtkChanSet", dg);
    XYLog("%s: channel switch ch=%u cc=%u bw=%u band=%u rv=%d\n", __FUNCTION__,
          (unsigned)req.control_ch, (unsigned)req.center_ch,
          (unsigned)req.bw, (unsigned)req.channel_band, rv);
    return rv;
}

int MtkMwx::
mcuStaUpdate(struct ieee80211com *ic, struct ieee80211_node *ni, bool add, bool isnew)
{
    uint8_t buf[640];
    size_t off;
    uint16_t tlvnum = 0, wnum = 0;
    struct mtk_sta_req_hdr *hdr;
    struct mtk_sta_rec_basic *basic;
    struct mtk_sta_rec_phy *phy;
    struct mtk_sta_rec_ra_info *ra;
    struct mtk_sta_rec_state *state;
    struct mtk_sta_rec_wtbl *wtbl;
    struct mtk_wtbl_generic *generic;
    struct mtk_wtbl_rx *wx;
    struct mtk_wtbl_hdr_trans *htr;
    struct mtk_wtbl_smps *smps;
    uint32_t st = 0;
    uint8_t wcid = fTxWcid;
    uint16_t aid = 0;
    uint8_t ampdu_param;
    int rv;
    char dg[192];

    if (ic == NULL || ni == NULL)
        return EINVAL;
    if (fHwType == MWX_HW_MT7925) {
        uint8_t buf[512];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaBasicArgs ba;
        struct Mwx7925StaPhyArgs pa;
        struct Mwx7925StaVhtArgs va;
        struct Mwx7925StaStateArgs sa;
        struct Mwx7925StaHdrTransArgs ha;
        uint8_t wcid = fTxWcid;
        uint16_t aid = (uint16_t)IEEE80211_AID(ni->ni_associd);
        bool ht = add && ieee80211_node_supports_ht(ni);
        bool vht = add && ieee80211_node_supports_vht(ni);
        bool g2 = (ni->ni_chan != NULL &&
                   ni->ni_chan != IEEE80211_CHAN_ANYC &&
                   IEEE80211_IS_CHAN_2GHZ(ni->ni_chan));
        uint16_t apBasicRate = 0, apLegacy = 0;
        uint8_t ampdu_param = ni->ni_ampdu_param & 0x1f;
        uint8_t rxmcs[10];
        uint8_t af, mm;
        uint32_t st = 0, off;
        int rv, mi;

        if (ampdu_param == 0)
            ampdu_param = (uint8_t)(ic->ic_ampdu_params & 0x1f);
        mwx7925StaApRates(ni->ni_rates.rs_rates, ni->ni_rates.rs_nrates,
                          g2, &apBasicRate, &apLegacy);
        memset(buf, 0, sizeof(buf));
        mwx7925TlvBufInit(&lb, buf + MWX7925_STA_REQ_HDR_SIZE,
                          sizeof(buf) - MWX7925_STA_REQ_HDR_SIZE);
        memset(&ba, 0, sizeof(ba));
        ba.connType = MWX7925_STA_CONN_TYPE_INFRA_AP;
        ba.connState = add ? MWX7925_STA_CONN_STATE_PORT_SECURE :
                             MWX7925_STA_CONN_STATE_DISCONNECT;
        ba.qos = (ni->ni_flags & IEEE80211_NODE_QOS) ? 1 : 0;
        ba.aid = aid;
        if ((ni->ni_macaddr[0] | ni->ni_macaddr[1] | ni->ni_macaddr[2] |
             ni->ni_macaddr[3] | ni->ni_macaddr[4] | ni->ni_macaddr[5]) != 0)
            mwx7925McuCopy(ba.peerAddr, ni->ni_macaddr, 6);
        else
            mwx7925McuCopy(ba.peerAddr, ni->ni_bssid, 6);
        ba.extraInfo = (uint16_t)(MWX7925_STA_EXTRA_INFO_VER |
                        ((add && isnew) ? MWX7925_STA_EXTRA_INFO_NEW : 0));
        if (mwx7925StaAddBasic(&lb, &ba) == NULL)
            return ENOSPC;
        if (add) {
            memset(&pa, 0, sizeof(pa));
            pa.basicRate = apBasicRate;
            pa.phyType = (uint8_t)((g2 ? 0x03u : (1u << 3)) |
                                   (ht ? (1u << 4) : 0) |
                                   (vht ? (1u << 5) : 0));
            af = (uint8_t)(ampdu_param & 3);
            mm = (uint8_t)((ampdu_param >> 2) & 7);
            if (vht) {
                uint8_t vaf = (uint8_t)((ni->ni_vhtcaps >>
                    IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT) & 7);
                if (vaf > af)
                    af = vaf;
            }
            pa.ampdu = (uint8_t)((af & 3) | (mm << 2));
            pa.maxAmpduLen = af;
            if (mwx7925StaAddPhy(&lb, &pa) == NULL)
                return ENOSPC;
            if (ht) {
                bool chbw = ni->ni_chw != 0;
                uint16_t htmask = (uint16_t)(0x0001 | (chbw ? 0x0002 : 0) |
                    0x000c | 0x0020 | (chbw ? 0x0040 : 0) | 0x0080 | 0x0300);
                uint16_t htc = (uint16_t)ni->ni_htcaps & htmask;
                if (mwx7925StaAddHt(&lb, htc) == NULL)
                    return ENOSPC;
            }
            if (vht) {
                uint16_t rxmap = ni->ni_vht_mcsinfo.rx_mcs_map;
                uint16_t txmap = ni->ni_vht_mcsinfo.tx_mcs_map;
                memset(&va, 0, sizeof(va));
                if (rxmap == 0 && txmap == 0) {
                    rxmap = ic->ic_vht_rx_mcs_map;
                    txmap = ic->ic_vht_tx_mcs_map;
                }
                va.vhtCap = (uint32_t)ni->ni_vhtcaps &
                    (0x3u | 0x10u | 0x20u | 0x80u | 0x700u | (7u << 23));
                va.rxMcsMap = (uint16_t)(rxmap | 0xfff0);
                va.txMcsMap = (uint16_t)(txmap | 0xfff0);
                if (mwx7925StaAddVht(&lb, &va) == NULL)
                    return ENOSPC;
            }
            memset(rxmcs, 0, sizeof(rxmcs));
            if (ht) {
                for (mi = 0; mi < 10; mi++)
                    rxmcs[mi] = ni->ni_rxmcs[mi];
            }
            if (mwx7925StaAddRaInfo(&lb, apLegacy,
                                    ht ? rxmcs : NULL) == NULL)
                return ENOSPC;
            memset(&sa, 0, sizeof(sa));
            sa.state = (aid != 0) ? 2 : 0;
            if (vht && ni->ni_chw != 0) {
                uint8_t bwcode;
                uint8_t rx_nss;
                uint16_t vmap = ni->ni_vht_mcsinfo.rx_mcs_map ?
                    le16toh(ni->ni_vht_mcsinfo.rx_mcs_map) :
                    le16toh(ic->ic_vht_rx_mcs_map);
                uint8_t max_nss = (fNicNss >= 1 && fNicNss <= 4) ?
                                  (uint8_t)fNicNss : 1;
                switch (ni->ni_chw) {
                case IEEE80211_CHAN_WIDTH_40:
                    bwcode = MWX7925_BSS_BW_40MHZ; break;
                case IEEE80211_CHAN_WIDTH_80:
                    bwcode = MWX7925_BSS_BW_80MHZ; break;
                case IEEE80211_CHAN_WIDTH_160:
                    bwcode = MWX7925_BSS_BW_160MHZ; break;
                default:
                    bwcode = MWX7925_BSS_BW_20MHZ; break;
                }
                rx_nss = mwx7925StaVhtNss(vmap, max_nss);
                sa.vhtOpmode = mwx7925StaVhtOpmode(bwcode, rx_nss);
            }
            if (mwx7925StaAddStateV2(&lb, &sa) == NULL)
                return ENOSPC;
            if (sa.state != 0) {
                uint8_t *ml = mwx7925TlvBufAdd(&lb, MWX7925_STA_REC_MLD, 28);
                if (ml == NULL)
                    return ENOSPC;
                mwx7925McuCopy(ml + 4, ni->ni_bssid, 6);
                mwx7925PutLe16(ml + 10, wcid);
                mwx7925PutLe16(ml + 14, wcid);
                ml[16] = 1;
                mwx7925PutLe16(ml + 20, wcid);
                ml[22] = 0;
            }
        }
        memset(&ha, 0, sizeof(ha));
        ha.fromDs = 0;
        ha.toDs = 1;
        ha.disRxHdrTran = 1;
        if (mwx7925StaAddHdrTrans(&lb, &ha) == NULL)
            return ENOSPC;
        off = MWX7925_STA_REQ_HDR_SIZE + lb.used;
        mwx7925StaFillReqHdr(buf, 0, 0, wcid, lb.count);
        rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
        fStaStatus = st;
        if (rv == 0 && st == 0)
            fStaAdded = add;
        {
            char hex[32], dgm[192];
            int hi;
            for (hi = 0; hi < (int)fMcuLastRspLen && hi < 12; hi++)
                snprintf(hex + hi * 2, 3, "%02x", fMcuLastRsp[hi]);
            hex[hi * 2] = '\0';
            snprintf(dgm, sizeof(dgm),
                     "%s wcid=%u add=%d status=0x%x rv=%d len=%u seq=%u rsp=%s mac=%02x%02x%02x%02x%02x%02x bss=%02x%02x%02x%02x%02x%02x",
                     (rv == 0 && st == 0) ? "ok" : "unavailable",
                     (unsigned)wcid, add ? 1 : 0, (unsigned)st, rv,
                     (unsigned)off, (unsigned)fMcuLastSeq, hex,
                     ni->ni_macaddr[0], ni->ni_macaddr[1], ni->ni_macaddr[2],
                     ni->ni_macaddr[3], ni->ni_macaddr[4], ni->ni_macaddr[5],
                     ni->ni_bssid[0], ni->ni_bssid[1], ni->ni_bssid[2],
                     ni->ni_bssid[3], ni->ni_bssid[4], ni->ni_bssid[5]);
            hwProp("MtkStaUpd", dgm);
        }
        XYLog("%s: MT7925 STA_REC_UPDATE add=%d new=%d rv=%d status=0x%x\n",
              __FUNCTION__, add ? 1 : 0, isnew ? 1 : 0, rv, (unsigned)st);
        return rv != 0 ? rv : (st == 0 ? 0 : EIO);
    }
    /* Linux STA_REC_BASIC.aid / WTBL partial_aid carry the AP-assigned AID
     * (vif->cfg.aid) so firmware's TIM/DTIM/power-save bookkeeping matches
     * the BSS we are associated with. Available from the assoc response on;
     * 0 before association. */
    aid = (uint16_t)IEEE80211_AID(ni->ni_associd);
    /* Linux mt76_connac_mcu_sta_tlv(): AMPDU factor/density come from the
     * AP's HT Capabilities A-MPDU Parameters byte (factor bits 0..1,
     * min-spacing bits 2..4).  Fall back to our advertised params if the
     * node has none. */
    ampdu_param = ni->ni_ampdu_param & 0x1f;
    if (ampdu_param == 0)
        ampdu_param = (uint8_t)(ic->ic_ampdu_params & 0x1f);
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);

    basic = (struct mtk_sta_rec_basic *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_BASIC, sizeof(*basic), &tlvnum);
    if (basic == NULL)
        return ENOSPC;
    basic->conn_type = htole32(STA_TYPE_AP | NETWORK_INFRA);
    basic->conn_state = add ? CONN_STATE_PORT_SECURE : CONN_STATE_DISCONNECT;
    basic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) ? 1 : 0;
    basic->aid = htole16(aid);
    memcpy(basic->peer_addr, ni->ni_macaddr, 6);
    basic->extra_info = htole16(EXTRA_INFO_VER | ((add && isnew) ? EXTRA_INFO_NEW : 0));

    if (add) {
        phy = (struct mtk_sta_rec_phy *)mtk_append_tlv(buf, &off, sizeof(buf),
                    STA_REC_PHY, sizeof(*phy), &tlvnum);
        if (phy == NULL)
            return ENOSPC;
        phy->basic_rate = htole16(0x0150);
        phy->phy_type = mtk_phy_mode_v2(ni);
        phy->ampdu = ampdu_param;
        phy->rcpi = 0xdc;

        ra = (struct mtk_sta_rec_ra_info *)mtk_append_tlv(buf, &off, sizeof(buf),
                    STA_REC_RA, sizeof(*ra), &tlvnum);
        if (ra == NULL)
            return ENOSPC;
        ra->legacy = htole16(RA_LEGACY_OFDM);
        if (ieee80211_node_supports_ht(ni)) {
            struct mtk_sta_rec_ht *ht;
            memcpy(ra->rx_mcs_bitmask, ni->ni_rxmcs, sizeof(ra->rx_mcs_bitmask));
            ht = (struct mtk_sta_rec_ht *)mtk_append_tlv(buf, &off, sizeof(buf),
                    STA_REC_HT, sizeof(*ht), &tlvnum);
            if (ht == NULL)
                return ENOSPC;
            ht->ht_cap = htole16(ni->ni_htcaps);
        }
        if (ieee80211_node_supports_vht(ni)) {
            struct mtk_sta_rec_vht *vht;
            uint16_t rxmap = ni->ni_vht_mcsinfo.rx_mcs_map;
            uint16_t txmap = ni->ni_vht_mcsinfo.tx_mcs_map;
            if (rxmap == 0 && txmap == 0) {
                rxmap = ic->ic_vht_rx_mcs_map;
                txmap = ic->ic_vht_tx_mcs_map;
            }
            vht = (struct mtk_sta_rec_vht *)mtk_append_tlv(buf, &off, sizeof(buf),
                    STA_REC_VHT, sizeof(*vht), &tlvnum);
            if (vht == NULL)
                return ENOSPC;
            vht->vht_cap = htole32(ni->ni_vhtcaps ? ni->ni_vhtcaps :
                                   ic->ic_vhtcaps);
            vht->vht_rx_mcs_map = rxmap;
            vht->vht_tx_mcs_map = txmap;
        }

        state = (struct mtk_sta_rec_state *)mtk_append_tlv(buf, &off, sizeof(buf),
                    STA_REC_STATE, sizeof(*state), &tlvnum);
        if (state == NULL)
            return ENOSPC;
        /* Linux MT76_STA_INFO_STATE_ASSOC (2) once the AP assign's an AID;
         * previously we always sent 0 (NONE), leaving the firmware station
         * state machine at NONE after association. */
        state->state = (aid != 0) ? 2 : 0;
        /* Linux mt76_connac_mcu_sta_tlv(): for VHT peers
         * state->vht_opmode = sta->deflink.bandwidth | (rx_nss-1)<<4.
         * bandwidth uses the IEEE80211_STA_RX_BW_* / CMD_CBW_* encoding
         * (0=20,1=40,2=80,3=160).  Leaving vht_opmode=0 told firmware the
         * station opmode was 20MHz/1SS; TXS of hardware-RA unicast data
         * showed rate=0x508 (VHT MCS8 2SS) but TXS0_BW=0 (20MHz), i.e.
         * uplink TCP ACKs/ICMP were capped to 20MHz and slowed the downlink.
         * Derive the advertised opmode from negotiated ni_chw and the
         * negotiated RX MCS map (number of supported spatial streams). */
        if (ieee80211_node_supports_vht(ni) && ni->ni_chw != 0) {
            uint8_t bwcode, rx_nss = 0;
            uint16_t vmap = le16toh(ni->ni_vht_mcsinfo.rx_mcs_map);
            int si;

            switch (ni->ni_chw) {
            case IEEE80211_CHAN_WIDTH_40:
                bwcode = CMD_CBW_40MHZ;
                break;
            case IEEE80211_CHAN_WIDTH_80:
                bwcode = CMD_CBW_80MHZ;
                break;
            case IEEE80211_CHAN_WIDTH_160:
                bwcode = (fHwType == MWX_HW_MT7922) ?
                         CMD_CBW_160MHZ : CMD_CBW_80MHZ;
                break;
            default:
                bwcode = CMD_CBW_20MHZ;
                break;
            }
            for (si = 0; si < 8; si++) {
                if (((vmap >> (si * 2)) & 0x3) != 0x3)
                    rx_nss++;
            }
            if (rx_nss == 0)
                rx_nss = (uint8_t)((fNicNss >= 1 && fNicNss <= 4) ? fNicNss : 1);
            if (rx_nss > 4)
                rx_nss = 4;
            state->vht_opmode = (uint8_t)((bwcode & 0x3) |
                                          (((rx_nss - 1) & 0x7) << 4));
        }
    }

    {
    bool ht = add && ieee80211_node_supports_ht(ni);
    bool vht = add && ieee80211_node_supports_vht(ni);
    struct mtk_wtbl_ht *wht = NULL;
    size_t wstart = off;
    /* Outer STA_REC_WTBL = wtbl_req_hdr + nested WTBL TLVs.  Append the
     * header-sized TLV first and grow its len as nested TLVs are appended
     * (Linux mt76_connac_mcu_add_nested_tlv).  The old pre-sized allocation
     * left a zero gap and put the nested TLVs outside the WTBL TLV, so the
     * firmware never programmed peer_addr/WTBL_RX/hdr_trans/HT/VHT. */
    wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_WTBL, sizeof(*wtbl), &tlvnum);
    if (wtbl == NULL)
        return ENOSPC;
    wtbl->wlan_idx_lo = wcid & 0xff;
    wtbl->wlan_idx_hi = wcid >> 8;
    wtbl->operation = WTBL_RESET_AND_SET;
    if (add) {
        generic = (struct mtk_wtbl_generic *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_GENERIC, sizeof(*generic), &wnum);
        if (generic == NULL)
            return ENOSPC;
        memcpy(generic->peer_addr, ni->ni_macaddr, 6);
        generic->muar_idx = 0;
        generic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) ? 1 : 0;
        generic->partial_aid = htole16(aid);

        wx = (struct mtk_wtbl_rx *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_RX, sizeof(*wx), &wnum);
        if (wx == NULL)
            return ENOSPC;
        wx->rca1 = 1;
        wx->rca2 = 1;
        wx->rv = 1;

        htr = (struct mtk_wtbl_hdr_trans *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_HDR_TRANS, sizeof(*htr), &wnum);
        if (htr == NULL)
            return ENOSPC;
        htr->no_rx_trans = fWtblHdrTrans ? 0 : 1;
        htr->to_ds = 1;

        smps = (struct mtk_wtbl_smps *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_SMPS, sizeof(*smps), &wnum);
        if (smps == NULL)
            return ENOSPC;
        smps->smps = 0;

        if (ht) {
            wht = (struct mtk_wtbl_ht *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_HT, sizeof(*wht), &wnum);
            if (wht == NULL)
                return ENOSPC;
            wht->ht = 1;
            wht->ldpc = 0;
            wht->af = (ampdu_param & 0x3);
            wht->mm = (ampdu_param >> 2) & 0x7;
        }
        if (vht) {
            struct mtk_wtbl_vht *wv;
            wv = (struct mtk_wtbl_vht *)mtk_append_tlv(buf, &off, sizeof(buf),
                    WTBL_VHT, sizeof(*wv), &wnum);
            if (wv == NULL)
                return ENOSPC;
            wv->vht = 1;
            wv->ldpc = 0;
            wv->dyn_bw = 0;
            wv->txop_ps = 0;
            if (wht != NULL) {
                uint8_t vaf = (uint8_t)((ni->ni_vhtcaps >>
                    IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT) & 7);
                if (vaf > wht->af)
                    wht->af = vaf;
            }
        }
    }
    wtbl->h.len = htole16((uint16_t)(off - wstart));
    }
    wtbl->tlv_num = htole16(wnum);

    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = wcid & 0xff;
    hdr->wlan_idx_hi = wcid >> 8;
    hdr->tlv_num = htole16(tlvnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;

    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    fStaStatus = st;
    if (rv == 0 && st == 0)
        fStaAdded = add;
    {
        char hex[32];
        int hi;
        for (hi = 0; hi < (int)fMcuLastRspLen && hi < 12; hi++)
            snprintf(hex + hi * 2, 3, "%02x", fMcuLastRsp[hi]);
        hex[hi * 2] = '\0';
        snprintf(dg, sizeof(dg), "%s wcid=%u add=%d status=0x%x rv=%d len=%u seq=%u rsp=%s mac=%02x%02x%02x%02x%02x%02x bss=%02x%02x%02x%02x%02x%02x",
                 (rv == 0 && st == 0) ? "ok" : "unavailable", (unsigned)wcid,
                 add ? 1 : 0, (unsigned)st, rv, (unsigned)off,
                 (unsigned)fMcuLastSeq, hex,
                 ni->ni_macaddr[0], ni->ni_macaddr[1], ni->ni_macaddr[2],
                 ni->ni_macaddr[3], ni->ni_macaddr[4], ni->ni_macaddr[5],
                 ni->ni_bssid[0], ni->ni_bssid[1], ni->ni_bssid[2],
                 ni->ni_bssid[3], ni->ni_bssid[4], ni->ni_bssid[5]);
    }
    hwProp("MtkStaUpd", dg);
    XYLog("%s: STA_REC_UPDATE add=%d new=%d rv=%d status=0x%x\n", __FUNCTION__,
          add ? 1 : 0, isnew ? 1 : 0, rv, (unsigned)st);
    return rv != 0 ? rv : (st == 0 ? 0 : EIO);
}

/*
 * Linux mt7921_mcu_sta_update(dev, NULL, vif, true, STATE_ASSOC) via
 * mt7921_bss_info_changed(BSS_CHANGED_ASSOC): create the BSS WTBL entry
 * (wcid = MWX_WTBL_RESERVED = 19, muar_idx 0x0e, peer_addr = BSSID) so the
 * firmware can decrypt group-addressed frames with the group key installed
 * on that wcid and apply BSS header translation.  Without this entry the
 * group-key STA_REC_KEY update is accepted but never takes effect.
 */
int MtkMwx::
mcuStaBssUpdate(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    uint8_t buf[192];
    size_t off = sizeof(struct mtk_sta_req_hdr);
    uint16_t tnum = 0, wnum = 0;
    struct mtk_sta_req_hdr *hdr;
    struct mtk_sta_rec_wtbl *wtbl;
    struct mtk_wtbl_generic *gen;
    struct mtk_wtbl_rx *wrx;
    struct mtk_wtbl_hdr_trans *htr;
    uint32_t st = 0;
    int rv;
    char dg[160];

    if (ic == NULL || ni == NULL)
        return EINVAL;
    if (fHwType == MWX_HW_MT7925) {
        uint8_t b2[64];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaHdrTransArgs ha;
        uint32_t st = 0, off2;
        int rv;

        memset(b2, 0, sizeof(b2));
        mwx7925TlvBufInit(&lb, b2 + MWX7925_STA_REQ_HDR_SIZE,
                          sizeof(b2) - MWX7925_STA_REQ_HDR_SIZE);
        memset(&ha, 0, sizeof(ha));
        ha.fromDs = 0;
        ha.toDs = 1;
        ha.disRxHdrTran = 1;
        if (mwx7925StaAddHdrTrans(&lb, &ha) == NULL)
            return ENOSPC;
        off2 = MWX7925_STA_REQ_HDR_SIZE + lb.used;
        mwx7925StaFillReqHdr(b2, 0, 0, (uint16_t)MWX_WTBL_RESERVED, lb.count);
        rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, b2, off2, &st);
        snprintf(dg, sizeof(dg),
                 "%s wcid=%u status=0x%x rv=%d len=%u bss=%02x:%02x:%02x:%02x:%02x:%02x",
                 (rv == 0 && st == 0) ? "ok" : "unavailable",
                 (unsigned)MWX_WTBL_RESERVED, (unsigned)st, rv, (unsigned)off2,
                 ni->ni_bssid[0], ni->ni_bssid[1], ni->ni_bssid[2],
                 ni->ni_bssid[3], ni->ni_bssid[4], ni->ni_bssid[5]);
        hwProp("MtkBssWtbl", dg);
        return rv != 0 ? rv : (st == 0 ? 0 : EIO);
    }
    memset(buf, 0, sizeof(buf));
    {
    size_t wstart = off;
    wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off, sizeof(buf),
        STA_REC_WTBL, sizeof(*wtbl), &tnum);
    if (wtbl == NULL)
        return ENOSPC;
    wtbl->wlan_idx_lo = MWX_WTBL_RESERVED & 0xff;
    wtbl->wlan_idx_hi = (MWX_WTBL_RESERVED >> 8) & 0xff;
    wtbl->operation = WTBL_RESET_AND_SET;
    gen = (struct mtk_wtbl_generic *)mtk_append_tlv(buf, &off, sizeof(buf),
        WTBL_GENERIC, sizeof(*gen), &wnum);
    if (gen == NULL)
        return ENOSPC;
    memcpy(gen->peer_addr, ni->ni_bssid, 6);
    gen->muar_idx = 0x0e;
    wrx = (struct mtk_wtbl_rx *)mtk_append_tlv(buf, &off, sizeof(buf),
        WTBL_RX, sizeof(*wrx), &wnum);
    if (wrx == NULL)
        return ENOSPC;
    wrx->rca1 = 1;
    wrx->rca2 = 1;
    wrx->rv = 1;
    htr = (struct mtk_wtbl_hdr_trans *)mtk_append_tlv(buf, &off, sizeof(buf),
        WTBL_HDR_TRANS, sizeof(*htr), &wnum);
    if (htr == NULL)
        return ENOSPC;
    htr->to_ds = 1;
    htr->no_rx_trans = fWtblHdrTrans ? 0 : 1;
    wtbl->tlv_num = htole16(wnum);
    wtbl->h.len = htole16((uint16_t)(off - wstart));
    }
    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = MWX_WTBL_RESERVED & 0xff;
    hdr->wlan_idx_hi = (MWX_WTBL_RESERVED >> 8) & 0xff;
    hdr->tlv_num = htole16(tnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    snprintf(dg, sizeof(dg), "%s wcid=%u status=0x%x rv=%d len=%u bss=%02x:%02x:%02x:%02x:%02x:%02x",
             (rv == 0 && st == 0) ? "ok" : "unavailable",
             (unsigned)MWX_WTBL_RESERVED, (unsigned)st, rv, (unsigned)off,
             ni->ni_bssid[0], ni->ni_bssid[1], ni->ni_bssid[2],
             ni->ni_bssid[3], ni->ni_bssid[4], ni->ni_bssid[5]);
    hwProp("MtkBssWtbl", dg);
    XYLog("%s: BSS WTBL wcid=%u rv=%d status=0x%x\n", __FUNCTION__,
          (unsigned)MWX_WTBL_RESERVED, rv, (unsigned)st);
    return rv != 0 ? rv : (st == 0 ? 0 : EIO);
}

/* P4 WPA2: STA_REC_KEY TLV (OpenBSD mt7921_mcu_add_key_tlv /
 * mwx_mcu_sta_key_update / mwx_mcu_sta_key_delete, CCMP hardware offload). */
int MtkMwx::
mcuStaKeyUpdate(struct ieee80211com *ic, struct ieee80211_key *k, bool add)
{
    uint8_t buf[256];
    size_t off;
    uint16_t tlvnum = 0;
    struct mtk_sta_req_hdr *hdr;
    struct mtk_sta_rec_sec *sec;
    struct mtk_sta_rec_sec_key *key = NULL;
    uint32_t st = 0;
    uint8_t wcid, muar_idx;
    bool group;
    int rv = 0, seq;
    char dg[200], hex[32];
    int hi;

    if (ic == NULL || k == NULL)
        return EINVAL;
    if (k->k_cipher != IEEE80211_CIPHER_CCMP)
        return EINVAL;
    if (fHwType == MWX_HW_MT7925) {
        uint8_t kb[160];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaKeyArgs ka;
        uint8_t bssid[6];
        uint16_t wcid;
        uint8_t muar;
        uint32_t st = 0, koff;
        int rv;

        group = (k->k_flags & IEEE80211_KEY_GROUP) != 0;
        wcid = group ? (uint16_t)MWX_WTBL_RESERVED : (uint16_t)fTxWcid;
        muar = group ? 0x0e : 0x00;
        memset(bssid, 0, 6);
        if (ic->ic_bss != NULL)
            mwx7925McuCopy(bssid, ic->ic_bss->ni_bssid, 6);
        memset(kb, 0, sizeof(kb));
        mwx7925TlvBufInit(&lb, kb + MWX7925_STA_REQ_HDR_SIZE,
                          sizeof(kb) - MWX7925_STA_REQ_HDR_SIZE);
        memset(&ka, 0, sizeof(ka));
        ka.add = add ? 1u : 0u;
        ka.txKey = group ? 0u : 1u;
        ka.keyType = group ? 0u : 1u;
        ka.isAuthenticator = 0;
        mwx7925McuCopy(ka.peerAddr, bssid, 6);
        ka.bssIdx = 0;
        ka.cipherId = (uint8_t)MWX7925_CIPHER_AES_CCMP;
        ka.keyId = k->k_id;
        ka.keyLen = (uint8_t)(k->k_len > 32 ? 32 : k->k_len);
        ka.wlanIdx = (uint8_t)wcid;
        ka.mgmtProt = 1;
        if (add)
            mwx7925McuCopy(ka.key, k->k_key, ka.keyLen);
        if (mwx7925StaAddKeyV3(&lb, &ka) == NULL)
            return ENOSPC;
        koff = MWX7925_STA_REQ_HDR_SIZE + lb.used;
        mwx7925StaFillReqHdr(kb, 0, muar, wcid, lb.count);
        rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, kb, koff, &st);
        noteEvent("KEY add kid=%u grp=%u wcid=%u rv=%d st=0x%x",
                  (unsigned)k->k_id, group ? 1u : 0u, (unsigned)wcid,
                  rv, (unsigned)st);
        snprintf(dg, sizeof(dg),
                 "%s op=%s kid=%u grp=%u wcid=%u status=0x%x rv=%d seq=%u",
                 (rv == 0 && st == 0) ? "ok" : "unavailable",
                 add ? "add" : "del", (unsigned)k->k_id, group ? 1u : 0u,
                 (unsigned)wcid, (unsigned)st, rv, (unsigned)fMcuLastSeq);
        hwProp("MtkKey", dg);
        hwProp(group ? "MtkKeyGroup" : "MtkKeyPair", dg);
        return rv != 0 ? rv : (st == 0 ? 0 : EIO);
    }
    group = (k->k_flags & IEEE80211_KEY_GROUP) != 0;
    wcid = group ? (uint8_t)MWX_WTBL_RESERVED : fTxWcid;
    /* Linux mt7921_set_key passes wcid to mt76_connac_mcu_alloc_sta_req(),
     * which sets hdr.muar_idx = mvif->omac_idx (0 for the first vif) for
     * pair and group keys alike; 0x0e belongs to WTBL_GENERIC only. */
    muar_idx = 0x00;
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);

    if (add) {
        sec = (struct mtk_sta_rec_sec *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_KEY, sizeof(*sec) + sizeof(struct mtk_sta_rec_sec_key), &tlvnum);
        if (sec == NULL)
            return ENOSPC;
        sec->add = 0;           /* connac2: inverted (0 = add, 1 = delete) */
        sec->n_cipher = 1;
        key = (struct mtk_sta_rec_sec_key *)((uint8_t *)sec + sizeof(*sec));
        key->cipher_id = MCU_CIPHER_AES_CCMP;
        key->cipher_len = (uint8_t)sizeof(*key);
        key->key_id = k->k_id;
        key->key_len = (uint8_t)(k->k_len > sizeof(key->key) ? sizeof(key->key) : k->k_len);
        memcpy(key->key, k->k_key, key->key_len);
    } else {
        sec = (struct mtk_sta_rec_sec *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_KEY, sizeof(*sec), &tlvnum);
        if (sec == NULL)
            return ENOSPC;
        sec->add = 1;
        sec->n_cipher = 0;
    }

    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = wcid & 0xff;
    hdr->wlan_idx_hi = wcid >> 8;
    hdr->tlv_num = htole16(tlvnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = muar_idx;

    if (add) {
        rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
        noteEvent("KEY add kid=%u grp=%u wcid=%u rv=%d st=0x%x",
                  (unsigned)k->k_id, group ? 1u : 0u, (unsigned)wcid,
                  rv, (unsigned)st);
        for (hi = 0; hi < (int)fMcuLastRspLen && hi < 12; hi++)
            snprintf(hex + hi * 2, 3, "%02x", fMcuLastRsp[hi]);
        hex[hi * 2] = '\0';
        snprintf(dg, sizeof(dg),
                 "%s op=add kid=%u grp=%u wcid=%u status=0x%x rv=%d seq=%u rsp=%s",
                 (rv == 0 && st == 0) ? "ok" : "unavailable",
                 (unsigned)k->k_id, group ? 1u : 0u, (unsigned)wcid,
                 (unsigned)st, rv, (unsigned)fMcuLastSeq, hex);
        hwProp("MtkKey", dg);
        hwProp(group ? "MtkKeyGroup" : "MtkKeyPair", dg);
        if (rv == 0 && st != 0)
            rv = EIO;
    } else {
        seq = mcuSendCmd(MCU_UNI_CMD_STA_REC_UPDATE, buf, off);
        if (seq < 0)
            rv = EIO;
        noteEvent("KEY del kid=%u grp=%u wcid=%u seq=%d",
                  (unsigned)k->k_id, group ? 1u : 0u, (unsigned)wcid, seq);
        snprintf(dg, sizeof(dg), "%s op=del kid=%u grp=%u wcid=%u seq=%d",
                 seq >= 0 ? "ok" : "unavailable", (unsigned)k->k_id,
                 group ? 1u : 0u, (unsigned)wcid, seq);
        hwProp("MtkKey", dg);
        hwProp(group ? "MtkKeyGroup" : "MtkKeyPair", dg);
    }
    XYLog("%s: key %s kid=%u grp=%d rv=%d status=0x%x\n", __FUNCTION__,
          add ? "add" : "del", (unsigned)k->k_id, group ? 1 : 0, rv, (unsigned)st);
    return rv;
}

int MtkMwx::
handleSetKey(struct ieee80211com *ic, struct ieee80211_node *ni,
             struct ieee80211_key *k)
{
    mtk_setkey_fn orig = (mtk_setkey_fn)fOrigSetKey;
    int rv;
    char dg[120];

    if (ic == NULL || k == NULL)
        return EINVAL;
    if (!fHwCrypto || k->k_cipher != IEEE80211_CIPHER_CCMP) {
        /* Software crypto path: default net80211 set_key stores the key
         * with IEEE80211_KEY_SWCRYPTO (+ AES ctx). TX encrypts in
         * startTx(); RX decrypts in ieee80211_inputm(). */
        rv = orig != NULL ? orig(ic, ni, k) : EINVAL;
        if (rv == 0 && k->k_cipher == IEEE80211_CIPHER_CCMP) {
            if (k->k_flags & IEEE80211_KEY_GROUP)
                fKeyGroupValid = true;
            else
                fKeyPairValid = true;
            if (fKeyPairValid && fKeyGroupValid) {
                (void)mcuSetDeepSleep(0);
                (void)mcuSetPsProfile(0);
                if (fHwType != MWX_HW_MT7925)
                    fPsReassert = true;
            }
        }
        snprintf(dg, sizeof(dg),
                 "%s op=sw-add kid=%u grp=%u cipher=%u len=%u rv=%d",
                 rv == 0 ? "ok" : "unavailable", (unsigned)k->k_id,
                 (k->k_flags & IEEE80211_KEY_GROUP) ? 1u : 0u,
                 (unsigned)k->k_cipher, (unsigned)k->k_len, rv);
        hwProp("MtkKey", dg);
        hwProp((k->k_flags & IEEE80211_KEY_GROUP) ? "MtkKeyGroup" : "MtkKeyPair",
               dg);
        return rv;
    }
    if (fInKeyUpdate)
        return EBUSY;
    fInKeyUpdate = true;
    {
        bool oldInject = fInjectRx;
        fInjectRx = false;
        rv = mcuStaKeyUpdate(ic, k, true);
        fInjectRx = oldInject;
    }
    fInKeyUpdate = false;
    if (rv == 0) {
        if (k->k_flags & IEEE80211_KEY_GROUP)
            fKeyGroupValid = true;
        else
            fKeyPairValid = true;
        if (fKeyPairValid && fKeyGroupValid) {
            (void)mcuSetDeepSleep(0);
            (void)mcuSetPsProfile(0);
            if (fHwType != MWX_HW_MT7925)
                fPsReassert = true;
        }
    }
    return rv;
}

void MtkMwx::
handleDeleteKey(struct ieee80211com *ic, struct ieee80211_node *ni,
                struct ieee80211_key *k)
{
    mtk_delkey_fn orig = (mtk_delkey_fn)fOrigDeleteKey;

    if (ic == NULL || k == NULL)
        return;
    if (!fHwCrypto || k->k_cipher != IEEE80211_CIPHER_CCMP) {
        bool group = (k->k_flags & IEEE80211_KEY_GROUP) != 0;
        uint8_t kid = k->k_id;
        enum ieee80211_cipher cipher = k->k_cipher;
        if (orig != NULL)
            orig(ic, ni, k);
        if (!fHwCrypto && cipher == IEEE80211_CIPHER_CCMP) {
            char dg[96];
            snprintf(dg, sizeof(dg), "ok op=sw-del kid=%u grp=%u",
                     (unsigned)kid, group ? 1u : 0u);
            hwProp("MtkKey", dg);
            hwProp(group ? "MtkKeyGroup" : "MtkKeyPair", dg);
            if (group)
                fKeyGroupValid = false;
            else
                fKeyPairValid = false;
        }
        return;
    }
    (void)mcuStaKeyUpdate(ic, k, false);
    if (k->k_flags & IEEE80211_KEY_GROUP)
        fKeyGroupValid = false;
    else
        fKeyPairValid = false;
}

int MtkMwx::
mwxDataTest(struct ieee80211com *ic)
{
    struct ieee80211_node *ni = ic != NULL ? ic->ic_bss : NULL;
    struct ieee80211_frame *wh;
    uint8_t fr[384];
    uint32_t off, ip_total, udp_len, frame_len;
    mbuf_t m;
    uint16_t txseq;
    int rv, t, k;
    uint32_t data0 = fRxData;
    char dg[200];

    if (ic == NULL || ni == NULL || ni->ni_chan == NULL)
        return EINVAL;
    memset(fr, 0, sizeof(fr));
    wh = (struct ieee80211_frame *)fr;
    wh->i_fc[0] = IEEE80211_FC0_VERSION_0 | IEEE80211_FC0_TYPE_DATA;
    wh->i_fc[1] = IEEE80211_FC1_DIR_TODS;
    IEEE80211_ADDR_COPY(wh->i_addr1, ni->ni_bssid);
    IEEE80211_ADDR_COPY(wh->i_addr2, ic->ic_myaddr);
    memset(wh->i_addr3, 0xff, IEEE80211_ADDR_LEN);
    txseq = ni->ni_txseq;
    *(uint16_t *)&wh->i_seq[0] = htole16(txseq << IEEE80211_SEQ_SEQ_SHIFT);
    ni->ni_txseq = (ni->ni_txseq + 1) & 0xfff;

    off = sizeof(struct ieee80211_frame);
    /* LLC/SNAP */
    fr[off++] = 0xaa;
    fr[off++] = 0xaa;
    fr[off++] = 0x03;
    fr[off++] = 0x00;
    fr[off++] = 0x00;
    fr[off++] = 0x00;
    fr[off++] = 0x08;
    fr[off++] = 0x00;
    /* IPv4 + UDP + DHCP Discover (broadcast) */
    {
        uint8_t *ip = fr + off;
        uint32_t dhcp_len = 244;
        uint16_t sum = 0;

        udp_len = 8 + dhcp_len;
        ip_total = 20 + udp_len;
        ip[0] = 0x45;
        ip[2] = (uint8_t)(ip_total >> 8);
        ip[3] = (uint8_t)ip_total;
        ip[4] = 0x12;
        ip[5] = 0x34;
        ip[6] = 0x40;
        ip[8] = 64;
        ip[9] = 17;
        memset(ip + 16, 0xff, 4);
        for (k = 0; k < 20; k += 2)
            sum += (uint16_t)(((uint16_t)ip[k] << 8) | ip[k + 1]);
        while (sum >> 16)
            sum = (uint16_t)((sum & 0xffff) + (sum >> 16));
        sum = (uint16_t)~sum;
        ip[10] = (uint8_t)(sum >> 8);
        ip[11] = (uint8_t)sum;
        {
            uint8_t *udp = ip + 20;
            udp[1] = 68;
            udp[3] = 67;
            udp[4] = (uint8_t)(udp_len >> 8);
            udp[5] = (uint8_t)udp_len;
        }
        {
            uint8_t *b = ip + 28;
            b[0] = 1;       /* op BOOTREQUEST */
            b[1] = 1;       /* htype ethernet */
            b[2] = 6;       /* hlen */
            b[4] = 0x4d;
            b[5] = 0x54;
            b[6] = 0x4b;
            b[7] = 0x01;    /* xid */
            b[10] = 0x80;   /* flags: broadcast */
            memcpy(b + 28, ic->ic_myaddr, 6);
            b[236] = 0x63;
            b[237] = 0x82;
            b[238] = 0x53;
            b[239] = 0x63;
            b[240] = 53;
            b[241] = 1;
            b[242] = 1;     /* DHCP Discover */
            b[243] = 255;
        }
        frame_len = off + ip_total;
    }

    m = getController() != NULL ? getController()->allocatePacket((UInt32)frame_len) : NULL;
    if (m == NULL) {
        hwProp("MtkDataTest", "unavailable:alloc");
        return ENOMEM;
    }
    memcpy(mbuf_data(m), fr, frame_len);
    mbuf_setdata(m, mbuf_data(m), frame_len);
    mbuf_pkthdr_setlen(m, frame_len);
    mbuf_setlen(m, frame_len);
    fDataTestTx++;
    rv = mwxTxFrame(ic, m, ni);
    mbuf_freem(m);
    if (rv == 0)
        fDataTestOk++;

    for (t = 0; t < 150; t++) {
        mcuPollRx();
        rxPollDataRing();
        if (fRxData > data0)
            break;
        IOSleep(20);
    }
    fDataTestRx = fRxData - data0;
    snprintf(dg, sizeof(dg),
             "%s tx=%u ok=%u rv=%d rx_data=%u total_data=%u data_inj=%u rx_len=%u rx_fc=%04x",
             (rv == 0 && fDataTestRx > 0) ? "ok" : (rv == 0 ? "partial" : "unavailable"),
             (unsigned)fDataTestTx, (unsigned)fDataTestOk, rv,
             (unsigned)fDataTestRx, (unsigned)fRxData,
             (unsigned)fRxDataInjected, (unsigned)fRxDataLen, (unsigned)fRxDataFc);
    hwProp("MtkDataTest", dg);
    XYLog("%s: %s\n", __FUNCTION__, dg);
    return rv;
}

/* P5 AMPDU/BA RX: configure WTBL_BA recipient + STA_REC_BA TLVs, following
 * Linux mt7921_mcu_uni_rx_ba() -> mt76_connac_mcu_sta_ba(). */
int MtkMwx::
mcuRxBaUpdate(uint8_t tid, bool enable, uint16_t ssn, uint16_t winsize,
              const uint8_t *peer, bool amsdu)
{
    uint8_t buf[192];
    struct mtk_sta_req_hdr *hdr;
    struct mtk_sta_rec_wtbl *wtbl;
    struct mtk_wtbl_ba *wba;
    struct mtk_sta_rec_ba *sba;
    size_t off;
    uint16_t tnum = 0;
    uint32_t st = 0;
    int rv;

    if (tid >= 8)
        return EINVAL;
    if (winsize == 0 || winsize > IEEE80211_BA_MAX_WINSZ)
        winsize = IEEE80211_BA_MAX_WINSZ;
    if (fHwType == MWX_HW_MT7925) {
        /* P10-3d: Connac3 MT7925 BA recipient update = single STA_REC_BA TLV
         * (WTLWireless staBa() / mt7925-macos baStaCmd: no WTBL_BA needed). */
        uint8_t bb[8 + 16];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaBaArgs ba;
        uint32_t st = 0;
        int rv;

        memset(bb, 0, sizeof(bb));
        mwx7925TlvBufInit(&lb, bb + 8, sizeof(bb) - 8);
        memset(&ba, 0, sizeof(ba));
        ba.tid = tid;
        ba.baType = MWX7925_BA_TYPE_RECIPIENT;
        ba.amsdu = (enable && amsdu) ? 1u : 0u;
        ba.baEn = enable ? (uint8_t)(1u << tid) : 0u;
        ba.ssn = enable ? ssn : 0u;
        ba.winsize = enable ? winsize : 0u;
        if (mwx7925StaAddBaUni(&lb, &ba) == NULL)
            return ENOSPC;
        mwx7925StaFillReqHdr(bb, 0, 0, fTxWcid, lb.count);
        rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, bb,
                               8 + lb.used, &st);
        fBaLastRv = rv != 0 ? rv : (st != 0 ? -1 : 0);
        fBaLastSt = st;
        fBaLastTid = tid;
        fBaLastSsn = ssn;
        fBaLastWin = winsize;
        (void)peer;
        return rv != 0 ? rv : (st != 0 ? EIO : 0);
    }
    /* 1) STA_REC_UPDATE with STA_REC_WTBL/WTBL_BA (WTBL_SET) */
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);
    wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_WTBL, sizeof(*wtbl) + sizeof(*wba), &tnum);
    if (wtbl == NULL)
        return ENOSPC;
    wtbl->wlan_idx_lo = fTxWcid & 0xff;
    wtbl->operation = WTBL_SET;
    wtbl->tlv_num = htole16(1);
    wtbl->wlan_idx_hi = fTxWcid >> 8;
    wba = (struct mtk_wtbl_ba *)((uint8_t *)wtbl + sizeof(*wtbl));
    wba->h.tag = htole16(WTBL_BA);
    wba->h.len = htole16((uint16_t)sizeof(*wba));
    wba->tid = tid;
    wba->ba_type = MT_BA_TYPE_RECIPIENT;
    wba->ba_winsize = htole16(enable ? winsize : 0);
    if (peer != NULL)
        memcpy(wba->peer_addr, peer, 6);
    wba->rst_ba_tid = tid;
    wba->rst_ba_sel = RST_BA_MAC_TID_MATCH;
    wba->rst_ba_sb = 1;
    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = fTxWcid & 0xff;
    hdr->wlan_idx_hi = fTxWcid >> 8;
    hdr->tlv_num = htole16(tnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    if (rv != 0 || st != 0) {
        fBaLastRv = rv != 0 ? rv : -1;
        fBaLastSt = st;
        return rv != 0 ? rv : EIO;
    }
    /* 2) STA_REC_UPDATE with STA_REC_BA */
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);
    tnum = 0;
    sba = (struct mtk_sta_rec_ba *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_BA, sizeof(*sba), &tnum);
    if (sba == NULL)
        return ENOSPC;
    sba->tid = tid;
    sba->ba_type = MT_BA_TYPE_RECIPIENT;
    sba->amsdu = (uint8_t)(amsdu ? 1 : 0); /* Linux: params->amsdu (ADDBA A-MSDU permitted) */
    sba->ba_en = (uint8_t)(enable ? (1u << tid) : 0u);
    sba->ssn = htole16(ssn);
    sba->winsize = htole16(winsize);
    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = fTxWcid & 0xff;
    hdr->wlan_idx_hi = fTxWcid >> 8;
    hdr->tlv_num = htole16(tnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;
    st = 0;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    fBaLastRv = rv != 0 ? rv : (st != 0 ? -1 : 0);
    fBaLastSt = st;
    fBaLastTid = tid;
    fBaLastSsn = ssn;
    fBaLastWin = winsize;
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

/* P7 experiment: TX A-MPDU (originator) BA setup, mirrors Linux
 * mt7921_mcu_uni_tx_ba -> mt76_connac_mcu_sta_ba(tx=true):
 * WTBL_BA originator (sn/winsize/ba_en) + STA_REC_BA originator. */
int MtkMwx::
mcuTxBaUpdate(uint8_t tid, bool enable, uint16_t ssn, uint16_t winsize)
{
    uint8_t buf[192];
    struct mtk_sta_req_hdr *hdr;
    struct mtk_sta_rec_wtbl *wtbl;
    struct mtk_wtbl_ba *wba;
    struct mtk_sta_rec_ba *sba;
    size_t off;
    uint16_t tnum = 0;
    uint32_t st = 0;
    int rv;

    if (tid >= 8)
        return EINVAL;
    if (winsize == 0 || winsize > IEEE80211_BA_MAX_WINSZ)
        winsize = IEEE80211_BA_MAX_WINSZ;
    if (fHwType == MWX_HW_MT7925) {
        /* P10-3d: Connac3 MT7925 BA originator update (STA_REC_BA only). */
        uint8_t bb[8 + 16];
        struct Mwx7925TlvBuf lb;
        struct Mwx7925StaBaArgs ba;
        uint32_t st = 0;
        int rv;

        memset(bb, 0, sizeof(bb));
        mwx7925TlvBufInit(&lb, bb + 8, sizeof(bb) - 8);
        memset(&ba, 0, sizeof(ba));
        ba.tid = tid;
        ba.baType = MWX7925_BA_TYPE_ORIGINATOR;
        ba.amsdu = 0;
        ba.baEn = enable ? (uint8_t)(1u << tid) : 0u;
        ba.ssn = enable ? ssn : 0u;
        ba.winsize = enable ? winsize : 0u;
        if (mwx7925StaAddBaUni(&lb, &ba) == NULL)
            return ENOSPC;
        mwx7925StaFillReqHdr(bb, 0, 0, fTxWcid, lb.count);
        rv = mcuSendWaitStatus(MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, bb,
                               8 + lb.used, &st);
        fTxBaLastRv = rv != 0 ? rv : (st != 0 ? -1 : 0);
        fTxBaLastSt = st;
        fTxBaLastTid = tid;
        fTxBaLastSsn = ssn;
        fTxBaLastWin = winsize;
        return rv != 0 ? rv : (st != 0 ? EIO : 0);
    }
    /* 1) STA_REC_UPDATE with STA_REC_WTBL/WTBL_BA (WTBL_SET) */
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);
    wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_WTBL, sizeof(*wtbl) + sizeof(*wba), &tnum);
    if (wtbl == NULL)
        return ENOSPC;
    wtbl->wlan_idx_lo = fTxWcid & 0xff;
    wtbl->operation = WTBL_SET;
    wtbl->tlv_num = htole16(1);
    wtbl->wlan_idx_hi = fTxWcid >> 8;
    wba = (struct mtk_wtbl_ba *)((uint8_t *)wtbl + sizeof(*wtbl));
    wba->h.tag = htole16(WTBL_BA);
    wba->h.len = htole16((uint16_t)sizeof(*wba));
    wba->tid = tid;
    wba->ba_type = MT_BA_TYPE_ORIGINATOR;
    wba->sn = htole16(enable ? ssn : 0);
    wba->ba_winsize = htole16(enable ? winsize : 0);
    wba->ba_en = enable ? 1 : 0;
    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = fTxWcid & 0xff;
    hdr->wlan_idx_hi = fTxWcid >> 8;
    hdr->tlv_num = htole16(tnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    fTxBaLastRv = rv != 0 ? rv : (st != 0 ? -1 : 0);
    fTxBaLastSt = st;
    fTxBaLastTid = tid;
    fTxBaLastSsn = ssn;
    fTxBaLastWin = winsize;
    if (rv != 0 || st != 0)
        return rv != 0 ? rv : EIO;
    /* 2) STA_REC_UPDATE with STA_REC_BA */
    memset(buf, 0, sizeof(buf));
    off = sizeof(struct mtk_sta_req_hdr);
    tnum = 0;
    sba = (struct mtk_sta_rec_ba *)mtk_append_tlv(buf, &off, sizeof(buf),
                STA_REC_BA, sizeof(*sba), &tnum);
    if (sba == NULL)
        return ENOSPC;
    sba->tid = tid;
    sba->ba_type = MT_BA_TYPE_ORIGINATOR;
    sba->amsdu = 0;
    sba->ba_en = (uint8_t)(enable ? (1u << tid) : 0u);
    sba->ssn = htole16(enable ? ssn : 0);
    sba->winsize = htole16(winsize);
    hdr = (struct mtk_sta_req_hdr *)buf;
    hdr->bss_idx = 0;
    hdr->wlan_idx_lo = fTxWcid & 0xff;
    hdr->wlan_idx_hi = fTxWcid >> 8;
    hdr->tlv_num = htole16(tnum);
    hdr->is_tlv_append = 1;
    hdr->muar_idx = 0;
    st = 0;
    rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf, off, &st);
    fTxBaLastRv = rv != 0 ? rv : (st != 0 ? -1 : 0);
    fTxBaLastSt = st;
    return rv != 0 ? rv : (st != 0 ? EIO : 0);
}

int MtkMwx::
handleAmpduTxStart(struct ieee80211com *ic, struct ieee80211_node *ni,
                   uint8_t tid)
{
    if (ic == NULL || ni == NULL || tid >= 8 || fMcuCoredump > 0)
        return EOPNOTSUPP;
    fTxBaStopReq[tid] = 0;
    fTxBaActReq[tid] = 1;
    fTxBaReqSsn[tid] = ni->ni_tx_ba[tid].ba_winstart;
    fTxBaReqWin[tid] = ni->ni_tx_ba[tid].ba_winsize ?
                       ni->ni_tx_ba[tid].ba_winsize : IEEE80211_BA_MAX_WINSZ;
    return 0;
}

void MtkMwx::
handleAmpduTxStop(struct ieee80211com *ic, struct ieee80211_node *ni,
                  uint8_t tid)
{
    (void)ic;
    (void)ni;
    if (tid >= 8)
        return;
    fTxBaActReq[tid] = 0;
    fTxBaStopReq[tid] = 1;
}

/* P8: background scan request from net80211 (scan while associated).
 * Runs off the caller's thread: only sets a flag; pollRx() starts the
 * firmware scan and handles its SCAN_DONE event / end_scan. */
int MtkMwx::
handleBgscanStart(struct ieee80211com *ic)
{
    if (ic == NULL || fMcuCoredump > 0 || !fFwLoaded || !fDmaInited)
        return EOPNOTSUPP;
    if (ic->ic_state != IEEE80211_S_RUN)
        return EOPNOTSUPP;
    /* A scan is already running (e.g. the end_scan window before
     * fBgScanActive clears): reject instead of reporting success without
     * queueing fBgScanReq, which would leave F_BGSCAN set with no scan. */
    if (fBgScanActive)
        return EOPNOTSUPP;
    /* P8: coalesce airportd's channel-subset burst.  A CoreWLAN/AutoJoin
     * scan arrives as ~7-13 sequential subset requests; without a cooldown
     * each one would start its own firmware scan (8-9s radio time).  Allow
     * one fresh bgscan per burst; subsequent subsets reuse the refreshed
     * node tree and return SCAN_DONE immediately. */
    if (fBgScanEndTick != 0 &&
        mach_absolute_time() - fBgScanEndTick < 4000000000ULL) {
        fBgScanSkips++;
        return EOPNOTSUPP;
    }
    fBgScanReq = 1;
    return 0;
}

/* P8: used by the bridge to defer APPLE80211_M_SCAN_DONE until a driver
 * background scan (started from setSCAN_REQ) has finished, so a single
 * airportd/CoreWLAN scan observes the refreshed node tree. */
int MtkMwx::
bgscanBusy() const
{
    return (fBgScanActive || fBgScanReq) ? 1 : 0;
}

/* P8: true for 4s after a bgscan ends (cooldown window). */
int MtkMwx::
bgscanRecent() const
{
    return (fBgScanEndTick != 0 &&
            mach_absolute_time() - fBgScanEndTick < 4000000000ULL) ? 1 : 0;
}

/* P5 sleep/wake: only deliver deferred SCAN_DONE while the net80211 state
 * machine is past INIT (powered down / sleeping returns to INIT and must not
 * post IO80211 events). */
int MtkMwx::
scanMsgAllowed() const
{
    return (fIc != NULL && fIc->ic_state > IEEE80211_S_INIT) ? 1 : 0;
}

int MtkMwx::
handleAmpduRxStart(struct ieee80211com *ic, struct ieee80211_node *ni,
                   uint8_t tid)
{
    uint16_t ssn = 0, winsize = IEEE80211_BA_MAX_WINSZ;
    const uint8_t *peer = NULL;
    bool oldInject, amsdu;
    int rv;

    if (ic == NULL || ni == NULL || tid >= 8 || fMcuCoredump > 0)
        return EOPNOTSUPP;
    ssn = ni->ni_rx_ba[tid].ba_winstart;
    if (ni->ni_rx_ba[tid].ba_winsize != 0)
        winsize = ni->ni_rx_ba[tid].ba_winsize;
    amsdu = (ni->ni_rx_ba[tid].ba_params & IEEE80211_ADDBA_AMSDU) != 0;
    peer = ni->ni_bssid;
    oldInject = fInjectRx;
    fInjectRx = false;
    rv = mcuRxBaUpdate(tid, true, ssn, winsize, peer, amsdu);
    fInjectRx = oldInject;
    if (rv == 0)
        fBaStarts++;
    return rv == 0 ? 0 : EOPNOTSUPP;
}

void MtkMwx::
handleAmpduRxStop(struct ieee80211com *ic, struct ieee80211_node *ni,
                  uint8_t tid)
{
    bool oldInject;
    if (ic == NULL || ni == NULL || tid >= 8 || fMcuCoredump > 0)
        return;
    oldInject = fInjectRx;
    fInjectRx = false;
    (void)mcuRxBaUpdate(tid, false, 0, 0, ni->ni_bssid, false);
    fInjectRx = oldInject;
    fBaStops++;
}

/*
 * Pre-program the association channel width from the scan node's HT/VHT
 * capabilities before AUTH.  Previously assocSetup configured 20MHz and
 * S_RUN issued a 20->80MHz CHANNEL_SWITCH right after ASSOC; that RLM command
 * can take ~150-200ms and drop the AP's first EAPOL M1, so the AP DEAUTHs
 * with reason 2 ~3s later (seen on cold boot / power-on).  Programming the
 * final width before AUTH lets S_RUN's mcuSetChannel hit the cached-value
 * fast path.  AssocResp negotiation still runs in net80211 afterwards and
 * S_RUN reprogrammes if the AP negotiates a different width.
 */
static void
mtkPreAssocChannelWidth(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    struct ieee80211_channel *chan;

    if (ic == NULL || ni == NULL)
        return;
    chan = ni->ni_chan;
    if (chan == NULL || chan == IEEE80211_CHAN_ANYC || chan->ic_freq == 0)
        return;
    if (!IEEE80211_IS_CHAN_5GHZ(chan))
        return;
    if (ieee80211_node_supports_vht(ni) &&
        (ic->ic_flags & IEEE80211_F_VHTON) &&
        ni->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_80MHZ &&
        ni->ni_vht_chan1 != 0) {
        u_int cf = ieee80211_ieee2mhz(ni->ni_vht_chan1, chan->ic_flags);
        if (cf != 0) {
            ni->ni_chw = IEEE80211_CHAN_WIDTH_80;
            chan->ic_center_freq1 = (u_int16_t)cf;
        }
        return;
    }
    if (ieee80211_node_supports_ht(ni) &&
        (ic->ic_flags & IEEE80211_F_HTON) &&
        (ni->ni_htcaps & IEEE80211_HTCAP_CBW20_40) &&
        (ic->ic_htcaps & IEEE80211_HTCAP_CBW20_40) &&
        IEEE80211_IS_CHAN_HT40(chan)) {
        uint8_t sco = ni->ni_htop0 & IEEE80211_HTOP0_SCO_MASK;
        if (sco == IEEE80211_HTOP0_SCO_SCA) {
            ni->ni_chw = IEEE80211_CHAN_WIDTH_40;
            chan->ic_center_freq1 = (u_int16_t)(chan->ic_freq + 10);
        } else if (sco == IEEE80211_HTOP0_SCO_SCB) {
            ni->ni_chw = IEEE80211_CHAN_WIDTH_40;
            chan->ic_center_freq1 = (u_int16_t)(chan->ic_freq - 10);
        }
    }
}

int MtkMwx::
assocSetup(struct ieee80211com *ic)
{
    struct ieee80211_node *ni;
    bool oldInject;
    int rv;
    char dg[160];

    if (ic == NULL || ic->ic_bss == NULL || ic->ic_bss->ni_chan == NULL)
        return EINVAL;
    if (fMcuCoredump > 0 || fCrashPending || fInReinit) {
        hwProp("MtkAssocSetup", fCrashPending ? "unavailable:recover-pending" :
              (fMcuCoredump > 0 ? "unavailable:fw-coredump" :
               "unavailable:reinit"));
        return EIO;
    }
    if (ic->ic_des_esslen == 0 || ic->ic_des_esslen > IEEE80211_NWID_LEN) {
        /* Apple80211 has not configured the target SSID/RSN yet.  Do not
         * send STA_REC/BSS commands with empty config: the state machine
         * will retry once a scan completes with the desired ESS set. */
        hwProp("MtkAssocSetup", "unavailable:no-ssid");
        return EINVAL;
    }
    ni = ic->ic_bss;
    fKeyPairValid = false;
    fKeyGroupValid = false;
    /* Re-association re-adds the STA/WTBL entry (below); any TX BA
     * originator session from the previous association is gone with it. */
    memset(fTxBaActive, 0, sizeof(fTxBaActive));
    memset(fTxBaActReq, 0, sizeof(fTxBaActReq));
    memset(fTxBaStopReq, 0, sizeof(fTxBaStopReq));
    fTxBaPortSeen = 0;
    /* Do not inject frames while issuing synchronous MCU commands (their
     * waits poll RX); prevents nested state transitions during setup. */
    oldInject = fInjectRx;
    fInjectRx = false;
    /* Drop any previous STA entry for this wcid before re-adding (macOS
     * auto-join/disassociate cycles otherwise hit duplicate-entry errors). */
    if (fStaAdded) {
        (void)mcuStaUpdate(ic, ni, false, false);
        fStaAdded = false;
    }
    rv = mcuSetChannel(ic, ni);
    if (rv == 0) {
        if (fHwType != MWX_HW_MT7925) {
            (void)mcuSetDeepSleep(0);
            (void)mcuSetPsProfile(0);
        }
        (void)mcuUpdateBss(ic, ni);
        if (fHwType != MWX_HW_MT7925)
            (void)mcuUniBssPs(0);
        /* P5: do not send UNI_BSS_INFO_BCNFT here.  Linux sends it only
         * when firmware beacon filtering/runtime PM is enabled; with our
         * always-awake station policy it is unnecessary (OpenBSD keeps it
         * under NOTYET as well). */
        if (fHwType == MWX_HW_MT7925)
            (void)mcuSetRtsThreshold(0x92bU, 2U);
        else
            (void)mcuSetRtsThresh(0x92b, 0);
        if (fHwType != MWX_HW_MT7925)
            (void)wtblUpdate(fTxWcid);
        rv = mcuStaUpdate(ic, ni, true, true);
        if (rv == 0 && fHwType != MWX_HW_MT7925)
            macApplyRtsThresh("assoc");
    }
    fInjectRx = oldInject;
    snprintf(dg, sizeof(dg),
             "%s flags=0x%x des=%u rsn=%u psk=%u nrates=%u r0=%02x htcap=0x%04x niflags=0x%x",
             rv == 0 ? "ok" : "unavailable", (unsigned)ic->ic_flags,
             (unsigned)ic->ic_des_esslen,
             (ic->ic_flags & IEEE80211_F_RSNON) ? 1u : 0u,
             (ic->ic_flags & IEEE80211_F_PSK) ? 1u : 0u,
             (unsigned)ni->ni_rates.rs_nrates,
             ni->ni_rates.rs_nrates ? (unsigned)ni->ni_rates.rs_rates[0] : 0u,
             (unsigned)ni->ni_htcaps, (unsigned)ni->ni_flags);
    hwProp("MtkAssocSetup", dg);
    return rv;
}

void MtkMwx::
rememberBssChan(const uint8_t bssid[6], uint8_t chan)
{
    if (bssid == NULL || chan == 0 || IEEE80211_IS_MULTICAST(bssid))
        return;
    if ((bssid[0] | bssid[1] | bssid[2] | bssid[3] | bssid[4] | bssid[5]) == 0)
        return;
    uint8_t band = (chan >= 1 && chan <= 14) ? 1 : 2;
    uint64_t now = mach_absolute_time();
    for (int i = 0; i < 16; i++) {
        if (fBssChanNum[i] != 0 &&
            memcmp(fBssChanBssid[i], bssid, 6) == 0) {
            fBssChanNum[i] = chan;
            fBssChanBand[i] = band;
            fBssChanTick[i] = now;
            return;
        }
    }
    uint32_t slot = fBssChanNext++ & 15;
    memcpy(fBssChanBssid[slot], bssid, 6);
    fBssChanNum[slot] = chan;
    fBssChanBand[slot] = band;
    fBssChanTick[slot] = now;
}

bool MtkMwx::
lookupKnownBssChan(const uint8_t bssid[6], uint8_t *chan, uint8_t *band) const
{
    if (bssid == NULL || chan == NULL)
        return false;
    uint64_t now = mach_absolute_time();
    for (int i = 0; i < 16; i++) {
        if (fBssChanNum[i] == 0 ||
            memcmp(fBssChanBssid[i], bssid, 6) != 0)
            continue;
        if (fBssChanTick[i] == 0 ||
            now - fBssChanTick[i] > 600000000000ULL)
            return false;
        *chan = fBssChanNum[i];
        if (band != NULL)
            *band = fBssChanBand[i] ? fBssChanBand[i] : 2;
        return true;
    }
    return false;
}

bool MtkMwx::
armJoinFastScanChannel(const uint8_t bssid[6], uint8_t chan, uint8_t band)
{
    if (fIc == NULL || bssid == NULL || chan == 0 || fScanTargetTried)
        return false;
    /* After 2 rapid fast retries the next rejoin normally falls back to a
     * full scan.  If airportd itself took >5.5s after the last AP DEAUTH
     * r=2 before issuing the join, the quick retry loop is no longer at
     * fault (and the AP stale window has likely elapsed): re-enable one
     * targeted fast scan instead of paying a ~5.5s full scan. */
    if (fFastScanStreak >= 2) {
        uint64_t now = mach_absolute_time();
        if (fLastDeauthTick != 0 && now - fLastDeauthTick > 5500000000ULL)
            fFastScanStreak = 0;
        else
            return false;
    }
    memcpy(fJoinScanBssid, bssid, 6);
    fJoinScanChan = chan;
    fJoinScanBand = band ? band : 2;
    fScanFastPending = true;
    fScanTargetTried = true;
    fFastScanStreak++;
    if (fIc->ic_state == IEEE80211_S_SCAN) {
        fScanPending = true;
        if (fScanActive)
            fScanRestartReq = true;
    }
    noteEvent("SCAN arm ch=%u b=%02x%02x%02x%02x%02x%02x",
              (unsigned)fJoinScanChan,
              fJoinScanBssid[0], fJoinScanBssid[1], fJoinScanBssid[2],
              fJoinScanBssid[3], fJoinScanBssid[4], fJoinScanBssid[5]);
    return true;
}

bool MtkMwx::
armJoinFastScan(const uint8_t bssid[6])
{
    if (fIc == NULL || bssid == NULL || !fLastRunValid || fLastRunChan == 0 ||
        fScanTargetTried)
        return false;
    uint64_t now = mach_absolute_time();
    if (fLastRunTick == 0 || now - fLastRunTick > 20000000000ULL)
        return false;
    if (!IEEE80211_ADDR_EQ(bssid, fLastRunBssid))
        return false;
    return armJoinFastScanChannel(bssid, fLastRunChan, fLastRunBand);
}

void MtkMwx::
scanStartAsync(struct ieee80211com *ic)
{
    int rs;
    char dg[160];

    if (ic == NULL)
        return;
    if (fMcuCoredump > 0 || fCrashPending || fInReinit) {
        fScanActive = false;
        hwProp("MtkHwScan", fCrashPending ? "unavailable:recover-pending" :
              (fMcuCoredump > 0 ? "unavailable:fw-coredump" :
               "unavailable:reinit"));
        return;
    }
    if (fBgScanActive) {
        (void)mcuHwScanCancel();
        fBgScanActive = 0;
        fBgScanTick = 0;
    }
    fBgScanReq = 0;
    if (ic->ic_flags & IEEE80211_F_BGSCAN)
        ic->ic_flags &= ~IEEE80211_F_BGSCAN;
    fScanAsyncRuns++;
    fScanPolls = 0;
    fScanStartTick = mach_absolute_time();
    fScanIdleTick = fScanStartTick;
    fScanDoneCount = 0;
    fScanDoneEid = 0;
    fScanTargetOnly = false;
    fScanFastDone = false;
    fScanDoneLen = 0;
    fRxFrames = 0;
    fRxBeacons = 0;
    fRxProbeResp = 0;
    fRxOtherKinds = 0;
    fRxAuthResp = 0;
    fRxAssocResp = 0;
    fRxAction = 0;
    fRxAmsdu = 0;
    fRxAmpdu = 0;
    fActCount = 0;
    fActLen = 0;
    memset(fActBuf, 0, sizeof(fActBuf));
    fBaStarts = fBaStops = 0;
    fBaLastTid = fBaLastSsn = fBaLastWin = 0;
    fBaLastRv = 0;
    fBaLastSt = 0;
    fBaRespN = fBaRespStatus = fBaRespTid = fBaRespBufsz = 0;
    fBaRespPolicy = fBaRespAmsdu = fBaRespTimeout = 0;
    fRxData = 0;
    fRxDataLen = 0;
    fRxDataFc = 0;
    fRxInjected = 0;
    fRxInjectFail = 0;
    fDataRxCount = 0;
    fDataRxFrames = 0;
    fMcuEvCount = 0;
    fMcuWanFrames = 0;
    fMcuOtherPkts = 0;
    fEid0Count = 0;
    fEid0Len = 0;
    memset(fEidHist, 0, sizeof(fEidHist));
    memset(fExtHist, 0, sizeof(fExtHist));

    ieee80211_reset_scan(&ic->ic_if);
    ieee80211_set_link_state(ic, LINK_STATE_DOWN);
#ifdef AIRPORT_WCL
    if (ic->ic_wcl_scan_requested && !ic->ic_wcl_scan_active)
        ic->ic_flags &= ~IEEE80211_F_ASCAN;
    else
        ic->ic_flags |= IEEE80211_F_ASCAN;
#else
    ic->ic_flags |= IEEE80211_F_ASCAN;
#endif
    ic->ic_state = IEEE80211_S_SCAN;
    fInjectRx = true;
    rs = -1;
    if (fScanFastPending) {
        fScanFastPending = false;
        if (fJoinScanChan != 0) {
            uint8_t ch = fJoinScanChan;
            uint8_t band = fJoinScanBand ? fJoinScanBand : 2;
            /* First join after boot has no prior RUN/channel cache; give the
             * single-channel dwell extra margin (150ms > 100ms beacon
             * interval) so every co-channel ESS node (e.g. .29 and .54 on
             * ch149) is reliably captured before WCL re-ranking. */
            uint16_t dwell = fLastRunValid ? 120 : 150;
            rs = mcuHwScanChans(ic, &ch, &band, 1, dwell);
            if (rs == 0) {
                fScanTargetOnly = true;
                noteEvent("SCAN fast ch=%u b=%02x%02x%02x%02x%02x%02x",
                          (unsigned)ch,
                          fJoinScanBssid[0], fJoinScanBssid[1],
                          fJoinScanBssid[2], fJoinScanBssid[3],
                          fJoinScanBssid[4], fJoinScanBssid[5]);
            }
        }
    }
    if (rs != 0)
        rs = mcuHwScan(ic);
    if (rs == 0) {
        fScanActive = true;
        snprintf(dg, sizeof(dg), "runs=%u started seq=%u fast=%d ch=%u",
                 (unsigned)fScanAsyncRuns, (unsigned)fScanSeq,
                 fScanTargetOnly ? 1 : 0, (unsigned)fJoinScanChan);
    } else {
        fScanActive = false;
        fScanTargetOnly = false;
        snprintf(dg, sizeof(dg), "runs=%u unavailable:send rv=%d",
                 (unsigned)fScanAsyncRuns, rs);
    }
    hwProp("MtkScanAsync", dg);
    hwProp("MtkHwScan", rs == 0 ? "ok" : "unavailable:send");
}

/* Hardware/WTBL rate adaptation chooses the on-air TX rate, so net80211's
 * software rate-control state (ni_txmcs) stays 0.  IO80211 queries (RATE /
 * MCS / MCS_VHT, used by system_profiler and the Wi-Fi menu) therefore
 * reported MCS0 / 65 Mbps for a VHT80 2SS link.  Derive the negotiated
 * maximum MCS from the peer's MCS maps so the reported rate matches the
 * associated link (e.g. MCS9 / 867 Mbps for 80MHz 2SS). */
static void
mtk_update_reported_txmcs(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    if (ic == NULL || ni == NULL)
        return;
    if (ieee80211_node_supports_vht(ni)) {
        uint16_t map = le16toh(ni->ni_vht_mcsinfo.tx_mcs_map);
        int i, maxmcs = -1;
        if (map != 0) {
            for (i = 0; i < 2; i++) {
                uint16_t v = (uint16_t)((map >> (i * 2)) & 0x3);
                if (v != 0x3) {         /* 3 = not supported */
                    int m = 7 + (int)v; /* 0:0-7, 1:0-8, 2:0-9 */
                    if (m > maxmcs)
                        maxmcs = m;
                }
            }
        }
        if (maxmcs >= 0) {
            ni->ni_txmcs = maxmcs;
            return;
        }
    }
    if (ieee80211_node_supports_ht(ni)) {
        int i;
        for (i = 15; i >= 0; i--) {
            if (ni->ni_rxmcs[i / 8] & (1U << (i % 8))) {
                ni->ni_txmcs = i;
                return;
            }
        }
    }
    ni->ni_txmcs = 0;
}

int MtkMwx::
handleNewState(struct ieee80211com *ic, int nstate_i, int arg)
{
    enum ieee80211_state nstate = (enum ieee80211_state)nstate_i;
    enum ieee80211_state ostate;
    mtk_newstate_fn orig = (mtk_newstate_fn)fOrigNewstate;
    int rv = 0;

    if (ic == NULL)
        return 0;
    if (fInNewState) {
        /* Re-entered from a frame injected while an MCU wait inside the
         * outer transition is polling RX. Defer to pollRx top level instead
         * of recursing (assocSetup -> mcuStaUpdate -> mcuWaitResp ->
         * mcuPollRx -> inputm -> new_state -> ...). */
        fPendingNs = nstate_i;
        fPendingNsArg = arg;
        fPendingNsValid = true;
        fNsDeferred++;
        return 0;
    }
    if (fHwType == MWX_HW_MT7925 && fMt7925BringupOnly) {
        /* P10-3d: MT7925 bring-up/scan-only must never run Connac2 RFCR
         * register writes, deep-sleep/PS commands, TX/RX BA, or peer
         * teardown from net80211 state transitions.  Pass straight through
         * to net80211 until the MT7925 join/data path is enabled. */
        return orig != NULL ? orig(ic, nstate, arg) : 0;
    }
    fInNewState = true;
    ostate = ic->ic_state;
    {
        const uint8_t *nb = (ic->ic_bss != NULL) ? ic->ic_bss->ni_bssid : NULL;
        noteEvent("NS %u>%u p%u b=%02x%02x%02x%02x%02x%02x",
                  (unsigned)ostate, (unsigned)nstate,
                  (ic->ic_bss != NULL && ic->ic_bss->ni_port_valid) ? 1u : 0u,
                  nb ? nb[0] : 0, nb ? nb[1] : 0, nb ? nb[2] : 0,
                  nb ? nb[3] : 0, nb ? nb[4] : 0, nb ? nb[5] : 0);
    }
    fNsCount++;
    fNsLastOstate = (uint32_t)ostate;
    fNsLastNstate = (uint32_t)nstate;
    fNsHist[fNsHistIdx & 7] = ((uint32_t)ostate << 8) | (uint32_t)nstate;
    fNsTs[fNsHistIdx & 7] = mach_absolute_time();
    {
        uint32_t pf = 0;
        if (ic->ic_bss != NULL) {
            if (ic->ic_bss->ni_port_valid) pf |= 1;
            if (ic->ic_bss->ni_associd != 0) pf |= 2;
            if (ic->ic_bss->ni_rx_ba[0].ba_state == IEEE80211_BA_AGREED) pf |= 4;
        }
        fNsPort[fNsHistIdx & 7] = pf;
    }
    fNsHistIdx++;
    /* Leaving RUN/AUTH/ASSOC down to SCAN/INIT: drop the firmware BSS
     * association and peer STA record (Arxusion AirportMtkWlan
     * mwx_newstate leave path).  A RUN->AUTH transition here is the
     * AP-DEAUTH teardown path; WCLleaveNetwork() still sends DISASSOC in
     * that state, so wait until SCAN/INIT to remove the firmware peer.
     * Without this the next AUTH reused wcid 1 on a stale peer record and
     * repeated AP-stale cycles could wedge/coredump the firmware. */
    if (fStaAdded && ostate >= IEEE80211_S_AUTH && ic->ic_bss != NULL &&
        (nstate == IEEE80211_S_INIT || nstate == IEEE80211_S_SCAN))
        teardownPeer(ic, nstate == IEEE80211_S_INIT ? "init" : "scan");
    switch (nstate) {
    case IEEE80211_S_INIT:
        fNsInit++;
        fLastRunValid = false;
        fLastRunChan = fLastRunBand = 0;
        fScanFastPending = false;
        fScanRestartReq = false;
        fScanTargetOnly = false;
        fScanTargetTried = false;
        fScanFastDone = false;
        fFastScanStreak = 0;
        fLastDeauthTick = 0;
        rv = orig != NULL ? orig(ic, nstate, arg) : 0;
        break;
    case IEEE80211_S_SCAN:
        fNsScan++;
        if (!fScanReady || !fFwLoaded || fMcuCoredump > 0) {
            rv = orig != NULL ? orig(ic, nstate, arg) : 0;
            break;
        }
#ifdef AIRPORT_WCL
        /* After an AP-initiated DEAUTH, leaveWCLNetwork() enters SCAN without
         * any WCL request yet; starting a full discovery scan here only
         * overlaps/churns with airportd's imminent fast-scan join (observed
         * 2-13s of NS 1>1 scan passes after the 3.1s AP deauth).  Wait for
         * the actual WCL join/scan request (which sets the flags and calls
         * newstate again) instead of scanning preemptively. */
        {
            uint64_t nowS = mach_absolute_time();
            bool recentDeauth = fLastDeauthTick != 0 &&
                nowS - fLastDeauthTick < 10000000000ULL;
            if (recentDeauth && !ic->ic_wcl_join_requested &&
                !ic->ic_wcl_scan_requested) {
                fScanPending = false;
                fScanRestartReq = false;
                /* P11b: this path bypasses proto newstate (no
                 * ieee80211_set_link_state(DOWN) call).  If the link was
                 * still UP (e.g. leave/abort right after the second join
                 * succeeded within the 10s post-deauth window), notify
                 * link-down from pollRx; otherwise IO80211/airportd stay
                 * "connected" while the driver scans (no DHCP/internet). */
                if (ic->ic_if.if_link_state == LINK_STATE_UP)
                    fLinkDownPending = true;
                noteEvent("SCAN skip post-deauth up=%u",
                          ic->ic_if.if_link_state == LINK_STATE_UP ? 1u : 0u);
                /* Complete the transition to SCAN locally (no hw scan yet;
                 * WCL's next scan/join request will start it).  Breaking
                 * without updating ic_state left it in S_AUTH, so
                 * beginWCLScan() rejected every airportd scan request as
                 * busy (scanErr) and auto-join stalled ~56s until a late
                 * WCLjoin. */
                ic->ic_state = IEEE80211_S_SCAN;
                break;
            }
        }
#endif
        /* Defer hw scan to pollRx (single-threaded owner of MCU/RX rings) */
        if (!fScanActive)
            fScanPending = true;
        /* Belt-and-suspenders: any SCAN transition (including normal branch)
         * that leaves ifp link_state UP without calling proto newstate must
         * still deliver a link-down notification from pollRx. */
        if (ic->ic_if.if_link_state == LINK_STATE_UP)
            fLinkDownPending = true;
        break;
    case IEEE80211_S_AUTH:
        fNsAuth++;
        /* A new join from SCAN starts on a (possibly different) BSSID:
         * allow the first stuck-port retry to try a direct on-channel AUTH
         * (with DEAUTH to clear AP stale state) before falling back to a
         * full SCAN. */
        if (ostate == IEEE80211_S_SCAN) {
            fStuckDirectTried = false;
            fEarlyRetryCount = 0;
            fEarlyRetryDone = false;
        }
        /* Firmware/hw scan resets RFCR to 0x000ce71a (DROP_OTHER_UC/TIM set).
         * Re-apply the init relax mask before AUTH so auth/assoc responses to
         * the current (private) MAC are not filtered out by RX address drop.
         * MT7925 uses the Connac3 band map / BSS_INFO RX filter, not RFCR. */
        if (fHwType != MWX_HW_MT7925) {
            regRmw(MT_WF_RFCR(0), 0, mtkRfcrRelaxMask());
            regRmw(MT_WF_RFCR(1), 0, mtkRfcrRelaxMask());
        }
        /* Only a real join from SCAN runs assocSetup + the pre-auth leave
         * DEAUTH.  RUN->AUTH (AP DEAUTH teardown) must NOT re-run assocSetup
         * or send another DEAUTH; WCLleaveNetwork() sends the DISASSOC leave
         * and the SCAN/INIT transition tears down the firmware peer. */
        if (ostate == IEEE80211_S_SCAN && !fCrashPending) {
            mtkPreAssocChannelWidth(ic, ic->ic_bss);
            int asrv = assocSetup(ic);
            if (asrv != 0) {
                noteEvent("AUTH setup-fail rv=%d", asrv);
                fScanFastPending = false;
                fScanRestartReq = false;
                fScanTargetOnly = false;
                fScanFastDone = false;
                if (asrv == ETIMEDOUT || fMcuCoredump > 0 || fCrashPending) {
                    /* MCU timeout / coredump: pollRx crash recovery will
                     * reset WFSYS + reload firmware and restart WCL reset. */
                    if (!fCrashPending) {
                        fCrashPending = true;
                        fCrashReason = fMcuCoredump > 0 ? 1 : 3;
                    }
                    break;
                }
                /* Transient MCU command failure (e.g. right after a scan
                 * cancel/restart): schedule a full scan retry instead; the
                 * WCL join stays pending. */
                fScanPending = true;
                break;
            }
            /* Clear AP-side stale STA/key state before AUTH.  With a fast
             * reboot the mesh node still has our private MAC's old session
             * and rejects the new ASSOC with Disassoc reason 8 (observed
             * 2026-12-26 10:35 boot) unless we explicitly leave first.
             * Send DEAUTH while still on the target channel and give the
             * mesh/backhaul 30ms to process it before the AUTH/ASSOC frames
             * (back-to-back DEAUTH+AUTH without delay left the old session's
             * 4-way handshake stalled for ~60s). */
            if (ic->ic_bss != NULL && ic->ic_send_mgmt != NULL &&
                (ic->ic_bss->ni_macaddr[0] | ic->ic_bss->ni_macaddr[1] |
                 ic->ic_bss->ni_macaddr[2] | ic->ic_bss->ni_macaddr[3] |
                 ic->ic_bss->ni_macaddr[4] | ic->ic_bss->ni_macaddr[5]) != 0 &&
                !IEEE80211_IS_MULTICAST(ic->ic_bss->ni_macaddr)) {
                uint8_t bss[6];
                uint32_t txs0 = fTxsCount, mgmt0 = fTxMgmt;
                uint32_t fail0 = fTxFail, err0 = fTxsErr;
                memcpy(bss, ic->ic_bss->ni_bssid, 6);
                (void)(*ic->ic_send_mgmt)(ic, ic->ic_bss,
                                          IEEE80211_FC0_SUBTYPE_DEAUTH,
                                          IEEE80211_REASON_AUTH_LEAVE, 0);
                IOSleep(30);
                noteEvent("AUTH leave bss=%02x%02x%02x%02x%02x%02x mgmt+%u fail+%u err+%u txs+%u/%u",
                          bss[0], bss[1], bss[2], bss[3], bss[4], bss[5],
                          (unsigned)(fTxMgmt - mgmt0), (unsigned)(fTxFail - fail0),
                          (unsigned)(fTxsErr - err0), (unsigned)(fTxsCount - txs0),
                          (unsigned)(fTxMgmt - mgmt0));
            }
        }
        rv = orig != NULL ? orig(ic, nstate, arg) : 0;
        break;
    case IEEE80211_S_ASSOC:
        fNsAssoc++;
        if (fHwType != MWX_HW_MT7925) {
            regRmw(MT_WF_RFCR(0), 0, mtkRfcrRelaxMask());
            regRmw(MT_WF_RFCR(1), 0, mtkRfcrRelaxMask());
        }
        rv = orig != NULL ? orig(ic, nstate, arg) : 0;
        break;
    case IEEE80211_S_RUN:
        /* RUN: re-enable hardware DROP_OTHER_UC (bit18) after the join-time
         * relaxed filter, while keeping all other relax bits (TIM/other-BSS/
         * mcast/bcast and AWDL A2/A3/mcast-filtered when armed) cleared.
         * DEV_INFO now carries the private WCL MAC (MtkMacReprog), so own
         * unicast still passes while other clients' unicast is dropped by the
         * MAC instead of flooding the RX ring + host pre-filter. */
        if (fHwType != MWX_HW_MT7925) {
            /* P11: keep hardware DROP_OTHER_UC cleared until the 4-way
             * handshake authorizes the port (ni_port_valid).  At RUN entry
             * this is usually still false; enabling DROP_OTHER_UC before
             * port authorization can drop the AP's EAPOL-1 (own unicast) and
             * make the AP time out with IEEE reason 15 for many rounds.  The
             * watchdog re-enables DROP_OTHER_UC once ni_port_valid becomes 1. */
            const uint32_t setBits =
                (ic->ic_bss != NULL && ic->ic_bss->ni_port_valid) ? 0x00040000U : 0U;
            const uint32_t mask = setBits | mtkRfcrRelaxMask();
            regRmw(MT_WF_RFCR(0), setBits, mask);
            regRmw(MT_WF_RFCR(1), setBits, mask);
        }
        fNsRun++;
        fReconnecting = false;
        fRunTick = mach_absolute_time();
        fRunEapolBase = fRxEapol;
        fRunBaseData = fRunDataRx;
        fRunBaseBeacon = fRunBeaconRx;
        fRunBaseProt = fRunProtRx;
        fRunBaseMgmtOther = fRunMgmtOther;
        fRunBaseCtl = fRunCtlRx;
        fRunBaseNotMe = fRxDropNotMe;
        fRunBaseObss = fRxDropOtherBss;
        fEarlyRetryDone = false;
        fScanFastPending = false;
        fScanRestartReq = false;
        fScanTargetOnly = false;
        fScanTargetTried = false;
        fScanFastDone = false;
        if (ic->ic_bss != NULL && ic->ic_bss->ni_chan != NULL &&
            ic->ic_bss->ni_chan != IEEE80211_CHAN_ANYC) {
            int ch = ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);
            if (ch > 0 && ch < 256) {
                memcpy(fLastRunBssid, ic->ic_bss->ni_bssid, 6);
                fLastRunChan = (uint8_t)ch;
                fLastRunBand = IEEE80211_IS_CHAN_2GHZ(ic->ic_bss->ni_chan) ? 1 : 2;
                fLastRunValid = true;
                fLastRunTick = fRunTick;
            }
        }
        if (fMcuCoredump == 0) {
            uint64_t cfgStart = mach_absolute_time();
            /* P5: re-assert full power after association.  OpenBSD mwx
             * sends deep-sleep off both in S_AUTH and again in S_RUN;
             * firmware can reset its PM state when the BSS becomes
             * connected, which leaves ~100 ms wake latency on RX. */
            bool oldInject = fInjectRx;
            fInjectRx = false;
            if (fHwType != MWX_HW_MT7925) {
                (void)mcuSetDeepSleep(0);
                (void)mcuSetPsProfile(0);
            }
            /* net80211 runs ieee80211_ht_negotiate() when the AssocResp
             * arrives (ieee80211_recv_assoc_resp), i.e. AFTER assocSetup()
             * already sent CHANNEL_SWITCH/RLM.  Since assocSetup now
             * pre-programs the negotiated 40/80MHz width (and mcuSetChannel
             * skips an identical cached config), this is usually a no-op;
             * it still reprograms if the AP negotiated a different width. */
            if (ic->ic_bss != NULL && ic->ic_bss->ni_associd != 0) {
                (void)mcuSetChannel(ic, ic->ic_bss);
                (void)mcuUpdateBss(ic, ic->ic_bss);
                /* Re-send EDCA now that the AssocResp WMM/EDCA IE has been
                 * parsed into ic_edca_ac (the pre-init call used defaults). */
                (void)mcuSetEdca(ic);
                /* Linux mt7921_mac_sta_event(ASSOC) sends a second
                 * STA_REC_UPDATE with state=ASSOC(2) (and updated AID/AMPDU
                 * params) once associated; deferring this would race with the
                 * AP's ADDBA Request, so do it before net80211 proceeds. */
                (void)mcuStaUpdate(ic, ic->ic_bss, true, false);
                /* Linux BSS_CHANGED_ASSOC: create BSS WTBL entry (wcid 19)
                 * so group keys on wcid 19 can decrypt multicast/broadcast. */
                (void)mcuStaBssUpdate(ic, ic->ic_bss);
                if (fHwType == MWX_HW_MT7925)
                    (void)mcuSetRtsThreshold(0x92bU, 2U);
                else
                    macApplyRtsThresh("run");
                mtk_update_reported_txmcs(ic, ic->ic_bss);
            }
            fInjectRx = oldInject;
            if (fHwType != MWX_HW_MT7925)
                fPsReassert = true;
            noteEvent("RUNcfg %ums",
                      (unsigned)((mach_absolute_time() - cfgStart) / 1000000ULL));
        }
        rv = orig != NULL ? orig(ic, nstate, arg) : 0;
        break;
    default:
        rv = orig != NULL ? orig(ic, nstate, arg) : 0;
        break;
    }
    fInNewState = false;
    return rv;
}

#ifdef __cplusplus
extern "C" {
#endif
extern uint64_t gMtkDecDurSum, gMtkDecDurMax, gMtkIfInDurSum, gMtkIfInDurMax;
extern uint32_t gMtkDecN, gMtkIfInN, gMtkCcmpFastN, gMtkCcmpSlowN;
extern uint32_t gMtkDecFailShort, gMtkDecFailPnLen, gMtkDecFailExtIv, gMtkDecFailNoKey;
extern uint32_t gMtkMicFailN, gMtkMicFailLen, gMtkMicFailHdr, gMtkMicFailFc;
extern uint32_t gMtkMicFailQos, gMtkMicFailSeq, gMtkMicFailRawLen;
extern uint64_t gMtkMicFailPn;
extern uint8_t gMtkMicFailRaw[48];
extern uint32_t gMtkLastDeauthReason, gMtkDeauthRxN;
extern uint32_t gMtkLastDisassocReason, gMtkDisassocRxN;
extern uint32_t gMtkLastDeauthState, gMtkLastDeauthRawLen;
extern uint8_t gMtkLastDeauthRaw[40];
extern uint32_t gMtkLastDisassocState, gMtkLastDisassocRawLen;
extern uint8_t gMtkLastDisassocRaw[40];
extern uint32_t gMtkBaReqBufsz, gMtkBaReqAmsdu, gMtkBaReqN, gMtkBaReqSsn;
#ifdef __cplusplus
}
#endif

void MtkMwx::
reportRxTxProps()
{
    if (fIc == NULL)
        return;
#ifdef MTK_DIAG
    reportRxTxPropsDiag();
#else
    {
        bool pv = fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
                  fIc->ic_bss->ni_port_valid;
        if (pv)
            fFastScanStreak = 0;
        fLastPortValid = pv;
        if ((uint32_t)fIc->ic_state != fLastStaState) {
            fLastStaState = (uint32_t)fIc->ic_state;
            hwProp("MtkStaState", ieee80211_state_name[fIc->ic_state]);
        }
        {
            uint32_t sig = (fKeyPairValid ? 1u : 0u) |
                           (fKeyGroupValid ? 2u : 0u) |
                           ((fIc->ic_bss != NULL &&
                             fIc->ic_bss->ni_port_valid) ? 4u : 0u) |
                           ((fRxErrors != 0) ? 8u : 0u);
            if (sig != fRelWpaSig) {
                fRelWpaSig = sig;
                char wd[80];
                snprintf(wd, sizeof(wd),
                         "pair=%u group=%u port=%u rx_err=%u",
                         fKeyPairValid ? 1u : 0u,
                         fKeyGroupValid ? 1u : 0u,
                         (fIc->ic_bss != NULL &&
                          fIc->ic_bss->ni_port_valid) ? 1u : 0u,
                         (unsigned)fRxErrors);
                hwProp("MtkWpa", wd);
            }
        }
    }
#endif
}

#ifdef MTK_DIAG
void MtkMwx::
reportRxTxPropsDiag()
{
    char dg[240];

    if (fIc == NULL)
        return;
    {
        bool pv = fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
                  fIc->ic_bss->ni_port_valid;
        if (pv)
            fFastScanStreak = 0;
        if (pv != fLastPortValid) {
            noteEvent("PORT %u st=%u aid=%u", pv ? 1u : 0u,
                      (unsigned)fIc->ic_state,
                      (unsigned)(fIc->ic_bss != NULL ?
                                 fIc->ic_bss->ni_associd : 0));
            fLastPortValid = pv;
        }
        if (gMtkDeauthRxN != fEvtLastDeauthN) {
            uint32_t kn = gMtkLastDeauthRawLen < 40 ?
                          gMtkLastDeauthRawLen : 40;
            fEvtLastDeauthN = gMtkDeauthRxN;
            noteEvent("DEA n=%u r=%u st=%u sa=%02x%02x%02x%02x%02x%02x b=%02x%02x%02x",
                      (unsigned)gMtkDeauthRxN, (unsigned)gMtkLastDeauthReason,
                      (unsigned)gMtkLastDeauthState,
                      kn > 10 ? gMtkLastDeauthRaw[10] : 0,
                      kn > 11 ? gMtkLastDeauthRaw[11] : 0,
                      kn > 12 ? gMtkLastDeauthRaw[12] : 0,
                      kn > 13 ? gMtkLastDeauthRaw[13] : 0,
                      kn > 14 ? gMtkLastDeauthRaw[14] : 0,
                      kn > 15 ? gMtkLastDeauthRaw[15] : 0,
                      kn > 16 ? gMtkLastDeauthRaw[16] : 0,
                      kn > 17 ? gMtkLastDeauthRaw[17] : 0,
                      kn > 18 ? gMtkLastDeauthRaw[18] : 0);
        }
        if (gMtkDisassocRxN != fEvtLastDisassocN) {
            uint32_t kn = gMtkLastDisassocRawLen < 40 ?
                          gMtkLastDisassocRawLen : 40;
            fEvtLastDisassocN = gMtkDisassocRxN;
            noteEvent("DISASSOC n=%u r=%u st=%u len=%u sa=%02x%02x%02x%02x%02x%02x",
                      (unsigned)gMtkDisassocRxN,
                      (unsigned)gMtkLastDisassocReason,
                      (unsigned)gMtkLastDisassocState, (unsigned)kn,
                      kn > 10 ? gMtkLastDisassocRaw[10] : 0,
                      kn > 11 ? gMtkLastDisassocRaw[11] : 0,
                      kn > 12 ? gMtkLastDisassocRaw[12] : 0,
                      kn > 13 ? gMtkLastDisassocRaw[13] : 0,
                      kn > 14 ? gMtkLastDisassocRaw[14] : 0,
                      kn > 15 ? gMtkLastDisassocRaw[15] : 0);
        }
    }
    if ((uint32_t)fIc->ic_state != fLastStaState) {
        fLastStaState = (uint32_t)fIc->ic_state;
        hwProp("MtkStaState", ieee80211_state_name[fIc->ic_state]);
    }
    {
        char ccg[80];
        snprintf(ccg, sizeof(ccg), "cc=%s src=%u n=%u hits=%u",
                 fCountryIE[0] ? fCountryIE : "00",
                 (unsigned)fCountrySrc, (unsigned)fCountryUpdates,
                 (unsigned)fCountryIeHits);
        hwProp("MtkCountry", ccg);
    }
    snprintf(dg, sizeof(dg),
             "%u beacon=%u probe=%u auth=%u assoc=%u data=%u other=%u injected=%u fail=%u action=%u amsdu=%u ampdu=%u hdrtrans=%u/%u ctlbar=%u",
             (unsigned)fRxFrames, (unsigned)fRxBeacons, (unsigned)fRxProbeResp,
             (unsigned)fRxAuthResp, (unsigned)fRxAssocResp, (unsigned)fRxData,
             (unsigned)fRxOtherKinds, (unsigned)fRxInjected, (unsigned)fRxInjectFail,
             (unsigned)fRxAction, (unsigned)fRxAmsdu, (unsigned)fRxAmpdu,
             (unsigned)fRxHdrTrans, (unsigned)fRxHdrTransDrop,
             (unsigned)fRxCtlBar);
    hwProp("MtkRxFrames", dg);
    {
        char ah[160];
        int ai, al = 0;
        unsigned an = (unsigned)(fActLen < 28 ? fActLen : 28);
        al += snprintf(ah + al, sizeof(ah) - (size_t)al, "n=%u len=%u raw=",
                       (unsigned)fActCount, (unsigned)fActLen);
        for (ai = 0; ai < (int)an && al < (int)sizeof(ah) - 3; ai++)
            al += snprintf(ah + al, sizeof(ah) - (size_t)al, "%02x", fActBuf[ai]);
        hwProp("MtkAction", ah);
    }
    {
        char bdg[192];
        snprintf(bdg, sizeof(bdg),
                 "starts=%u stops=%u tid=%u ssn=%u win=%u rv=%d st=0x%x bs=%u fix=%u "
                 "tmo=%d gapw=%d garm=%u tarm=%u",
                 (unsigned)fBaStarts, (unsigned)fBaStops,
                 (unsigned)fBaLastTid, (unsigned)fBaLastSsn,
                 (unsigned)fBaLastWin, (int)fBaLastRv, (unsigned)fBaLastSt,
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_rx_ba[0].ba_state : 0),
                 (unsigned)fActionBssFix,
                 (int)((fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_rx_ba[0].ba_timeout_val : 0),
                 (int)((fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_rx_ba[0].ba_gapwait : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_rx_ba[0].ba_gap_armed : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_rx_ba[0].ba_to_armed : 0));
        hwProp("MtkBa", bdg);
        snprintf(bdg, sizeof(bdg),
                 "n=%u status=%u tid=%u bufsz=%u policy=%u amsdu=%u tmo=%u",
                 (unsigned)fBaRespN, (unsigned)fBaRespStatus,
                 (unsigned)fBaRespTid, (unsigned)fBaRespBufsz,
                 (unsigned)fBaRespPolicy, (unsigned)fBaRespAmsdu,
                 (unsigned)fBaRespTimeout);
        hwProp("MtkBaResp", bdg);
        snprintf(bdg, sizeof(bdg),
                 "cap=%d en=%d seen=%d st0=%d act0=%d act6=%d last[tid=%d ssn=%u win=%u rv=%d st=0x%x]",
                 (fIc != NULL && (fIc->ic_caps & IEEE80211_C_TX_AMPDU)) ? 1 : 0,
                 fTxBaEnable, fTxBaPortSeen,
                 (fIc != NULL && fIc->ic_bss != NULL) ?
                     fIc->ic_bss->ni_tx_ba[0].ba_state : -1,
                 fTxBaActive[0], fTxBaActive[6],
                 fTxBaLastTid, (unsigned)fTxBaLastSsn,
                 (unsigned)fTxBaLastWin, fTxBaLastRv,
                 (unsigned)fTxBaLastSt);
        hwProp("MtkTxBaState", bdg);
    }
    snprintf(dg, sizeof(dg),
             "frames=%u ok=%u fail=%u mgmt=%u data=%u bytes=%u lastlen=%u lastfc=%02x%02x pid=%u",
             (unsigned)fTxFrames, (unsigned)fTxOk, (unsigned)fTxFail,
             (unsigned)fTxMgmt, (unsigned)fTxData, (unsigned)fTxBytes,
             (unsigned)fTxLastLen, fTxLastFc[0], fTxLastFc[1],
             (unsigned)fTxLastPid);
    hwProp("MtkTx", dg);
    snprintf(dg, sizeof(dg),
             "n=%u scan=%u auth=%u assoc=%u run=%u init=%u last=%u>%u poll=%u scan_active=%u defer=%u",
             (unsigned)fNsCount, (unsigned)fNsScan, (unsigned)fNsAuth,
             (unsigned)fNsAssoc, (unsigned)fNsRun, (unsigned)fNsInit,
             (unsigned)fNsLastOstate, (unsigned)fNsLastNstate,
             (unsigned)fPollTicks, fScanActive ? 1u : 0u, (unsigned)fNsDeferred);
    hwProp("MtkNewState", dg);
    snprintf(dg, sizeof(dg),
             "eapol_tx=%u eapol_rx=%u prot_tx=%u prot_rx=%u hwdec=%u rx_err=%u pair=%u group=%u port=%u keyflags=0x%x tx1=%u tx2=%u tx3=%u tx4=%u rx1=%u rx2=%u rx3=%u rx4=%u",
             (unsigned)fTxEapol, (unsigned)fRxEapol, (unsigned)fTxProt,
             (unsigned)fRxProt, (unsigned)fRxHwdec, (unsigned)fRxErrors,
             fKeyPairValid ? 1u : 0u, fKeyGroupValid ? 1u : 0u,
             (fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid) ? 1u : 0u,
             fIc->ic_bss != NULL ? (unsigned)(fIc->ic_bss->ni_flags &
                 (IEEE80211_NODE_TXRXPROT | IEEE80211_NODE_RXPROT | IEEE80211_NODE_TXPROT)) : 0u,
             (unsigned)fTxEapolKind[0], (unsigned)fTxEapolKind[1],
             (unsigned)fTxEapolKind[2], (unsigned)fTxEapolKind[3],
             (unsigned)fRxEapolKind[0], (unsigned)fRxEapolKind[1],
             (unsigned)fRxEapolKind[2], (unsigned)fRxEapolKind[3]);
    hwProp("MtkWpa", dg);
    {
        char rdbg[360];
        int rl = 0;
        rl += snprintf(rdbg + rl, sizeof(rdbg) - (size_t)rl,
            "run[data=%u beacon=%u prot=%u mgmt_other=%u ctl=%u] snap[valid=%u fc=%02x%02x len=%u raw=",
            (unsigned)fRunDataRx, (unsigned)fRunBeaconRx, (unsigned)fRunProtRx,
            (unsigned)fRunMgmtOther, (unsigned)fRunCtlRx,
            (unsigned)fRunSnapValid, fRunSnapFc[0], fRunSnapFc[1],
            (unsigned)fRunSnapLen);
        for (int ri = 0; ri < 24 && rl < (int)sizeof(rdbg) - 4; ri++)
            rl += snprintf(rdbg + rl, sizeof(rdbg) - (size_t)rl, "%02x", fRunSnap[ri]);
        rl += snprintf(rdbg + rl, sizeof(rdbg) - (size_t)rl,
            "] my=%02x:%02x:%02x:%02x:%02x:%02x ac=%02x:%02x:%02x:%02x:%02x:%02x",
            fIc->ic_myaddr[0], fIc->ic_myaddr[1], fIc->ic_myaddr[2],
            fIc->ic_myaddr[3], fIc->ic_myaddr[4], fIc->ic_myaddr[5],
            fIc->ic_ac.ac_enaddr[0], fIc->ic_ac.ac_enaddr[1],
            fIc->ic_ac.ac_enaddr[2], fIc->ic_ac.ac_enaddr[3],
            fIc->ic_ac.ac_enaddr[4], fIc->ic_ac.ac_enaddr[5]);
        hwProp("MtkRunDbg", rdbg);
        {
            char jdbg[420];
            int jl = 0;
            jl += snprintf(jdbg + jl, sizeof(jdbg) - (size_t)jl,
                "rfcr=%08x/%08x rsn[icpr=%u icakm=%u node[pr=%u akm=%u ciph=%u caps=%u grp=%u niflags=%08x]]",
                (unsigned)regRead(MT_WF_RFCR(0)), (unsigned)regRead(MT_WF_RFCR(1)),
                (unsigned)(fIc ? fIc->ic_rsnprotos : 0),
                (unsigned)(fIc ? fIc->ic_rsnakms : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_rsnprotos : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_rsnakms : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_rsnciphers : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_rsncaps : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_rsngroupcipher : 0),
                (unsigned)(fIc && fIc->ic_bss ? fIc->ic_bss->ni_flags : 0));
            hwProp("MtkJoinInfo", jdbg);
        }
        {
            char hx[320];
            int hl = 0;
            hl += snprintf(hx + hl, sizeof(hx) - (size_t)hl,
                "len=%u raw=", (unsigned)fTxMgmtSnapLen);
            uint32_t n = fTxMgmtSnapLen < 64 ? fTxMgmtSnapLen : 64;
            for (uint32_t i = 0; i < n && hl < (int)sizeof(hx) - 3; i++)
                hl += snprintf(hx + hl, sizeof(hx) - (size_t)hl, "%02x", fTxMgmtSnap[i]);
            hwProp("MtkTxMgmtSnap", hx);
        }
        {
            char hx[320];
            int hl = 0;
            hl += snprintf(hx + hl, sizeof(hx) - (size_t)hl,
                "len=%u raw=", (unsigned)fRxAssocSnapLen);
            uint32_t n = fRxAssocSnapLen < 64 ? fRxAssocSnapLen : 64;
            for (uint32_t i = 0; i < n && hl < (int)sizeof(hx) - 3; i++)
                hl += snprintf(hx + hl, sizeof(hx) - (size_t)hl, "%02x", fRxAssocSnap[i]);
            hwProp("MtkRxAssocSnap", hx);
        }
    }
    snprintf(dg, sizeof(dg),
             "frames=%u ok=%u fail=%u mgmt=%u data=%u bytes=%u lastlen=%u lastfc=%02x%02x pid=%u",
             (unsigned)fTxFrames, (unsigned)fTxOk, (unsigned)fTxFail,
             (unsigned)fTxMgmt, (unsigned)fTxData, (unsigned)fTxBytes,
             (unsigned)fTxLastLen, fTxLastFc[0], fTxLastFc[1],
             (unsigned)fTxLastPid);
    hwProp("MtkTx", dg);
    snprintf(dg, sizeof(dg),
             "rssi=%d lvl=%u bad=%u good=%u", (int)fTxRssiAvg,
             (unsigned)fTxRateLevel, (unsigned)fTxRateBad,
             (unsigned)fTxRateGood);
    hwProp("MtkTxCtrl", dg);
    {
        /* RSSI/noise reporting diagnostics: IO80211 getRSSI() returns
         * negative dBm from ni_rssi; getNOISE() negates getBSSNoise()
         * (-95 => +95) matching the itlwm convention.  Publish both raw
         * values so system_profiler's "Signal / Noise" can be audited
         * against driver state without extra tools. */
        int rssi_dbm = (fIc->ic_bss != NULL) ?
            ((int)fIc->ic_bss->ni_rssi + MTK_MIN_DBM) : -100;
        int noise_dbm = (int)getBSSNoise();
        snprintf(dg, sizeof(dg), "rssi=%d noise=%d unit=dBm",
                 rssi_dbm, noise_dbm);
        hwProp("MtkRssi", dg);
        if (fIc != NULL) {
            int rssi_ok = 0;
            if (fIc->ic_bss != NULL && fIc->ic_node_checkrssi != NULL)
                rssi_ok = (*fIc->ic_node_checkrssi)(fIc, fIc->ic_bss) ? 1 : 0;
            snprintf(dg, sizeof(dg),
                     "rssi_ok=%d bgfails=%u bg=%d dis=%d reqs=%u runs=%u ok=%u",
                     rssi_ok,
                     (unsigned)fIc->ic_bgscan_fail,
                     (fIc->ic_flags & IEEE80211_F_BGSCAN) ? 1 : 0,
                     (fIc->ic_flags & IEEE80211_F_DISABLE_BG_AUTO_CONNECT) ? 1 : 0,
                     (unsigned)fRoamReqCount,
                     (unsigned)fBgScanRuns, (unsigned)fBgScanDone);
            hwProp("MtkRoam", dg);
        }
    }
    snprintf(dg, sizeof(dg),
             "len=%u fc=%02x%02x wcid=%u pid=%u rate=0x%x dma=%u/%u",
             (unsigned)fTxLastLen, fTxLastFc[0], fTxLastFc[1],
             (unsigned)fTxWcid, (unsigned)fTxLastPid,
             (unsigned)fTxLastRate, (unsigned)fDmaTx.prod,
             (unsigned)fDmaTx.count);
    hwProp("MtkTxLast", dg);
    {
        struct mtk_mwx_desc *rxd = (struct mtk_mwx_desc *)fDmaRx.desc.vaddr;
        uint32_t rxctrl = 0, mcmd = regRead(MT_MCU_CMD);
        char dg2[1024];

        if (rxd != NULL && fDmaRx.count > 0)
            rxctrl = le32toh(rxd[fDmaRx.cons % fDmaRx.count].ctrl);
        snprintf(dg2, sizeof(dg2),
                 "rx[cons=%u prod=%u cpu=%u dma=%u raw=%08x ctrl=%08x seen=%u frm=%u bus=%u doneseen=%u doneonly=%u mism=%u] "
                 "tx[cons=%u prod=%u cpu=%u dma=%u] "
                 "mcu[fwdl=%u/%u mcu=%u/%u ev=%u wan=%u oth=%u cd=%u] "
                 "int[sta=%08x ena=%08x mcmd=%08x laststa=%08x lastmcmd=%08x] eid0=%u "
                 "rxrate[mode=%u idx=%u nsts=%u fm=%u v0=%08x v1=%08x drssi=%d dv0=%08x bssrssi=%d] "
                 "bat[calls=%u ne=%u max=%u sum=%u] txrace=%u rxpendmax=%u rxhigh=%u ps[more=%u stat=%u]",
                 (unsigned)fDmaRx.cons, (unsigned)fDmaRx.prod,
                 (unsigned)regRead(MT_RX_DATA_RING_BASE + MT_DMA_CPU_IDX),
                 (unsigned)regRead(MT_RX_DATA_RING_BASE + MT_DMA_DMA_IDX),
                 (unsigned)fRxRawDmaIdx, (unsigned)rxctrl,
                 (unsigned)fDataRxCount, (unsigned)fDataRxFrames,
                 (unsigned)fRxBusErr, (unsigned)fRxDmaDoneSeen,
                 (unsigned)fRxDmaDoneOnly, (unsigned)fRxIdxMismatch,
                 (unsigned)fDmaTx.cons, (unsigned)fDmaTx.prod,
                 (unsigned)regRead(MT_TX_DATA_RING_BASE + MT_DMA_CPU_IDX),
                 (unsigned)regRead(MT_TX_DATA_RING_BASE + MT_DMA_DMA_IDX),
                 (unsigned)regRead(MT_RX_FWDL_RING_BASE + MT_DMA_CPU_IDX),
                 (unsigned)regRead(MT_RX_FWDL_RING_BASE + MT_DMA_DMA_IDX),
                 (unsigned)regRead(MT_RX_MCU_RING_BASE + MT_DMA_CPU_IDX),
                 (unsigned)regRead(MT_RX_MCU_RING_BASE + MT_DMA_DMA_IDX),
                 (unsigned)fMcuEvCount, (unsigned)fMcuWanFrames,
                 (unsigned)fMcuOtherPkts, (unsigned)fMcuCoredump,
                 (unsigned)regRead(MT_WFDMA0_HOST_INT_STA),
                 (unsigned)regRead(MT_WFDMA0_HOST_INT_ENA),
                 (unsigned)mcmd, (unsigned)fLastHostIntSta,
                 (unsigned)fLastMcuCmd, (unsigned)fEid0Count,
                 (unsigned)fRxRateMode, (unsigned)fRxRateIdx,
                 (unsigned)fRxRateNsts, (unsigned)((fRxRateV0 >> 12) & 7),
                 (unsigned)fRxRateV0,
                 (unsigned)fRxRateV1, (int)fRxDataRssi,
                 (unsigned)fRxDataRateV0,
                 (fIc->ic_bss != NULL) ?
                     ((int)fIc->ic_bss->ni_rssi + MTK_MIN_DBM) : -100,
                 (unsigned)fRxRingCalls, (unsigned)fRxNonEmptyCalls,
                 (unsigned)fRxBatchMax, (unsigned)fRxBatchSum,
                 (unsigned)fTxRaceCount, (unsigned)fRxPendingMax,
                 (unsigned)fRxPendHigh,
                 (unsigned)fRxMoreData, (unsigned)fRxPsStat);
        hwProp("MtkRing", dg2);
        snprintf(dg2, sizeof(dg2),
                 "txlat[n=%u max_us=%llu avg_us=%llu] pollgap[last_us=%llu avg_us=%llu max_us=%llu big=%u] "
                 "dur[poll_us=%llu mcu_us=%llu rx_us=%llu ifin_us=%llu] "
                 "hal[alloc_max_us=%llu alloc_avg_us=%llu inp_max_us=%llu inp_avg_us=%llu parse_max_us=%llu parse_avg_us=%llu n=%u] "
                 "split[prep_avg=%llu node_avg=%llu rel_avg=%llu copy_avg=%llu set_avg=%llu loop_avg=%llu loop_max=%llu] "
                 "dec[avg_us=%llu max_us=%llu n=%u fast=%u slow=%u] ifin_int[avg_us=%llu max_us=%llu n=%u] "
                 "icmp[n=%u last_int_us=%llu max_int_us=%llu last_tx_us=%llu max_tx_us=%llu last_tail_us=%llu max_tail_us=%llu last_txs_us=%llu max_txs_us=%llu txs_n=%u hw[last=%d slow=%d fast=%d max=%d n=%u]] "
                 "bcn[slow=%u aligned=%u last_delta_us=%llu max_delta_us=%llu] "
                 "own[bc=%u tim=%u dtim=%u min=%llu max=%llu last=%llu "
                 "sl_al=%u fs_al=%u sl_tim=%u fs_tim=%u last_own_us=%llu "
                 "gb=%u/%u/%u/%u timraw=%u:%02x:%u:%u]",
                 (unsigned)fTxLatCount,
                 (unsigned long long)(fTxLatMax / 1000ULL),
                 (unsigned long long)(fTxLatCount ?
                     ((fTxLatSum / (uint64_t)fTxLatCount) / 1000ULL) : 0ULL),
                 (unsigned long long)(fPollGapLast / 1000ULL),
                 (unsigned long long)(fPollGapAvg / 1000ULL),
                 (unsigned long long)(fPollGapMax / 1000ULL),
                 (unsigned)fPollGapBig,
                 (unsigned long long)(fPollDurMax / 1000ULL),
                 (unsigned long long)(fPollMcuDurMax / 1000ULL),
                 (unsigned long long)(fPollRxDurMax / 1000ULL),
                 (unsigned long long)(fIfInputDurMax / 1000ULL),
                 (unsigned long long)(fRxAllocDurMax / 1000ULL),
                 (unsigned long long)(fRxTimedN ? fRxAllocDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxInputmDurMax / 1000ULL),
                 (unsigned long long)(fRxTimedN ? fRxInputmDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxParseDurMax / 1000ULL),
                 (unsigned long long)(fRxParseDurN ? fRxParseDurSum / (1000ULL * fRxParseDurN) : 0),
                 (unsigned)fRxTimedN,
                 (unsigned long long)(fRxTimedN ? fRxPrepDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxTimedN ? fRxNodeDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxTimedN ? fRxRelDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxTimedN ? fRxCopyDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxTimedN ? fRxSetDurSum / (1000ULL * fRxTimedN) : 0),
                 (unsigned long long)(fRxLoopN ? fRxLoopDurSum / (1000ULL * fRxLoopN) : 0),
                 (unsigned long long)(fRxLoopDurMax / 1000ULL),
                 (unsigned long long)(gMtkDecN ? gMtkDecDurSum / (1000ULL * gMtkDecN) : 0),
                 (unsigned long long)(gMtkDecDurMax / 1000ULL),
                 (unsigned)gMtkDecN,
                 (unsigned)gMtkCcmpFastN, (unsigned)gMtkCcmpSlowN,
                 (unsigned long long)(gMtkIfInN ? gMtkIfInDurSum / (1000ULL * gMtkIfInN) : 0),
                 (unsigned long long)(gMtkIfInDurMax / 1000ULL),
                 (unsigned)gMtkIfInN,
                 (unsigned)gMtkIcmp.count,
                 (unsigned long long)(gMtkIcmp.last_internal / 1000ULL),
                 (unsigned long long)(gMtkIcmp.max_internal / 1000ULL),
                 (unsigned long long)(gMtkIcmp.last_tx / 1000ULL),
                 (unsigned long long)(gMtkIcmp.max_tx / 1000ULL),
                 (unsigned long long)(gMtkIcmp.last_tail / 1000ULL),
                 (unsigned long long)(gMtkIcmp.max_tail / 1000ULL),
                 (unsigned long long)(gMtkIcmp.last_txs_lat / 1000ULL),
                 (unsigned long long)(gMtkIcmp.max_txs_lat / 1000ULL),
                 (unsigned)gMtkIcmp.txs_count,
                 (int)gMtkIcmp.last_hw_delta_us,
                 (int)gMtkIcmp.slow_hw_delta_us,
                 (int)gMtkIcmp.fast_hw_delta_us,
                 (int)gMtkIcmp.max_hw_delta_us,
                 (unsigned)gMtkIcmp.hw_n,
                 (unsigned)gMtkIcmp.slow_count,
                 (unsigned)gMtkIcmp.slow_bcn_aligned,
                 (unsigned long long)(gMtkIcmp.last_bcn_delta / 1000ULL),
                 (unsigned long long)(gMtkIcmp.max_bcn_delta / 1000ULL),
                 (unsigned)gMtkIcmp.own_bcn_count,
                 (unsigned)gMtkIcmp.own_bcn_tim_count,
                 (unsigned)gMtkIcmp.own_bcn_dtim_count,
                 (unsigned long long)(gMtkIcmp.own_bcn_min_gap / 1000ULL),
                 (unsigned long long)(gMtkIcmp.own_bcn_max_gap / 1000ULL),
                 (unsigned long long)(gMtkIcmp.own_bcn_last_gap / 1000ULL),
                 (unsigned)gMtkIcmp.slow_own_aligned,
                 (unsigned)gMtkIcmp.fast_own_aligned,
                 (unsigned)gMtkIcmp.slow_tim_set,
                 (unsigned)gMtkIcmp.fast_tim_set,
                 (unsigned long long)(gMtkIcmp.last_own_delta / 1000ULL),
                 (unsigned)gMtkIcmp.own_bcn_gap_lt80,
                 (unsigned)gMtkIcmp.own_bcn_gap_80_120,
                 (unsigned)gMtkIcmp.own_bcn_gap_120_180,
                 (unsigned)gMtkIcmp.own_bcn_gap_gt180,
                 (unsigned)gMtkIcmp.last_tim_aid,
                 (unsigned)gMtkIcmp.last_tim_bctrl,
                 (unsigned)gMtkIcmp.last_tim_dcnt,
                 (unsigned)gMtkIcmp.last_tim_set);
        hwProp("MtkTiming", dg2);
        snprintf(dg2, sizeof(dg2),
                 "basic=%d ps=%d bcnft=%d bcn=%u dtim=%u phy=0x%x psre=%u aid=%u "
                 "bssid=%02x:%02x:%02x:%02x:%02x:%02x "
                 "chw=%u htop=0x%02x htcap=0x%04x cf1=%u cflag=0x%x "
                 "vhtc=0x%08x vhtw=%u vhtmap[tx=0x%04x rx=0x%04x txmcs=%d]",
                 (int)fBssBasicStatus, (int)fBssPsStatus,
                 (int)fBssBcnftStatus, (unsigned)fBssBcnInt,
                 (unsigned)fBssDtim, (unsigned)fBssPhymode,
                 (unsigned)fPsReassertCount,
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     IEEE80211_AID(fIc->ic_bss->ni_associd) : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[0] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[1] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[2] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[3] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[4] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_bssid[5] : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_chw : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_htop0 : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_htcaps : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL && fIc->ic_bss->ni_chan != NULL) ?
                     fIc->ic_bss->ni_chan->ic_center_freq1 : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL && fIc->ic_bss->ni_chan != NULL) ?
                     fIc->ic_bss->ni_chan->ic_flags : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_vhtcaps : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_vht_chanwidth : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     le16toh(fIc->ic_bss->ni_vht_mcsinfo.tx_mcs_map) : 0),
                 (unsigned)((fIc != NULL && fIc->ic_bss != NULL) ?
                     le16toh(fIc->ic_bss->ni_vht_mcsinfo.rx_mcs_map) : 0),
                 (int)((fIc != NULL && fIc->ic_bss != NULL) ? fIc->ic_bss->ni_txmcs : 0));
        hwProp("MtkBss", dg2);
        if (fIc != NULL) {
            int ci, nv160 = 0, nv80 = 0, nht40 = 0, n5g = 0;
            char cc[96];
            for (ci = 1; ci <= IEEE80211_CHAN_MAX; ci++) {
                uint32_t cf = fIc->ic_channels[ci].ic_flags;
                if (cf == 0)
                    continue;
                if (cf & IEEE80211_CHAN_5GHZ)
                    n5g++;
                if (cf & IEEE80211_CHAN_VHT160)
                    nv160++;
                if (cf & IEEE80211_CHAN_VHT80)
                    nv80++;
                if (cf & IEEE80211_CHAN_HT40)
                    nht40++;
            }
            snprintf(cc, sizeof(cc), "vht160=%d vht80=%d ht40=%d c5g=%d",
                     nv160, nv80, nht40, n5g);
            hwProp("MtkChanCap", cc);
        }
        /* Full scan-tree dump (BSSID/RSSI/channel/HT/VHT width) to compare
         * mesh nodes and correlate association choice with throughput. */
        if (fIc != NULL) {
            struct ieee80211_node *sni;
            char sa[2048];
            int sl = 0, sn = 0;
            uint32_t iemax = 0, ieover = 0, ien = 0;
            sa[0] = '\0';
            RB_FOREACH(sni, ieee80211_tree, &fIc->ic_tree) {
                if (sni->ni_esslen == 0 || sni->ni_chan == NULL ||
                    sni->ni_chan->ic_freq == 0)
                    continue;
                ien++;
                if (sni->ni_rsnie_tlv_len > iemax)
                    iemax = sni->ni_rsnie_tlv_len;
                if (sni->ni_rsnie_tlv_len > 1024)
                    ieover++;
                if (sn >= 24 || sl > (int)sizeof(sa) - 120)
                    break;
                sl += snprintf(sa + sl, sizeof(sa) - (size_t)sl,
                    "%s%c%c%c%c@%02x:%02x:%02x:%02x:%02x:%02x(ch%u,rssi=%d,"
                    "hw0=%02x,vw=%u,htc=%04x,vc=%08x,ie=%u)",
                    sl ? ";" : "",
                    (sni->ni_essid[0] >= 0x20 && sni->ni_essid[0] < 0x7f) ?
                        sni->ni_essid[0] : '.',
                    (sni->ni_esslen > 1 && sni->ni_essid[1] >= 0x20 && sni->ni_essid[1] < 0x7f) ?
                        sni->ni_essid[1] : '.',
                    (sni->ni_esslen > 2 && sni->ni_essid[2] >= 0x20 && sni->ni_essid[2] < 0x7f) ?
                        sni->ni_essid[2] : '.',
                    (sni->ni_esslen > 3 && sni->ni_essid[3] >= 0x20 && sni->ni_essid[3] < 0x7f) ?
                        sni->ni_essid[3] : '.',
                    sni->ni_bssid[0], sni->ni_bssid[1], sni->ni_bssid[2],
                    sni->ni_bssid[3], sni->ni_bssid[4], sni->ni_bssid[5],
                    (unsigned)ieee80211_chan2ieee(fIc, sni->ni_chan),
                    (int)sni->ni_rssi + MTK_MIN_DBM,
                    (unsigned)sni->ni_htop0, (unsigned)sni->ni_vht_chanwidth,
                    (unsigned)sni->ni_htcaps, (unsigned)sni->ni_vhtcaps,
                    (unsigned)sni->ni_rsnie_tlv_len);
                sn++;
            }
            hwProp("MtkScanAll", sn ? sa : "none");
            {
                char ieg[96];
                snprintf(ieg, sizeof(ieg), "max=%u over1024=%u n=%u",
                         (unsigned)iemax, (unsigned)ieover, (unsigned)ien);
                hwProp("MtkIeMax", ieg);
            }
        }
        {
        uint32_t ts0 = readTsfLo();
        IODelay(100);
        uint32_t ts1 = readTsfLo();
        int32_t tsdiff = (int32_t)(ts1 - ts0);
        snprintf(dg2, sizeof(dg2),
                 "txs[last=%d slow=%d fast=%d max=%d n=%u ps=%u txdel=%u raw=%08x] "
                 "bcn_ph[last=%d slow=%d fast=%d] "
                 "slow_per[n=%u last=%u bcn_delta=%u] "
                 "bcn_hw[gap=%u min=%u max=%u] "
                 "decomp[off=%d txpre=%d rxpost=%d] "
                 "tsfd[pre=%d air=%d rxw=%d tsfchk=%d/%u] "
                 "kick[req=%d dma=%d first=%d] "
                 "offmin[%d..%d n=%u] kpre=%d rpmin=%d "
                 "pingab[st_n=%u st_avg=%llu st_max=%llu nost_n=%u nost_avg=%llu nost_max=%llu]",
                 (int)gMtkIcmp.last_hw_delta_us,
                 (int)gMtkIcmp.slow_hw_delta_us,
                 (int)gMtkIcmp.fast_hw_delta_us,
                 (int)gMtkIcmp.max_hw_delta_us,
                 (unsigned)gMtkIcmp.hw_n,
                 (unsigned)gMtkIcmp.txs_ps_flag,
                 (unsigned)gMtkIcmp.txs_txdelay_us,
                 (unsigned)gMtkIcmp.txs_raw0,
                 (int)gMtkIcmp.reply_phase_us,
                 (int)gMtkIcmp.slow_phase_us,
                 (int)gMtkIcmp.fast_phase_us,
                 (unsigned)gMtkIcmp.slow_period_n,
                 (unsigned)gMtkIcmp.slow_period_us,
                 (unsigned)gMtkIcmp.slow_bcn_delta,
                 (unsigned)gMtkIcmp.own_bcn_hw_gap,
                 (unsigned)gMtkIcmp.own_bcn_hw_min,
                 (unsigned)gMtkIcmp.own_bcn_hw_max,
                 (int)gMtkIcmp.tsf_off_us,
                 (int)gMtkIcmp.tx_pre_us,
                 (int)gMtkIcmp.rx_post_us,
                 (int)(int32_t)(gMtkIcmp.txs_hw_ts - gMtkIcmp.icmp_req_tsf_lo),
                 (int)(int32_t)(gMtkIcmp.reply_hw_ts - gMtkIcmp.txs_hw_ts),
                 (int)(int32_t)(gMtkIcmp.icmp_reply_tsf_lo - gMtkIcmp.reply_hw_ts),
                 (int)tsdiff, (unsigned)ts1,
                 (int)gMtkIcmp.icmp_kick_us,
                 (int)gMtkIcmp.icmp_dma_us,
                 (int)gMtkIcmp.icmp_dma_first_us,
                 (int)gMtkIcmp.tsf_off_min_us,
                 (int)gMtkIcmp.tsf_off_max_us,
                 (unsigned)gMtkIcmp.tsf_off_n,
                 (int)gMtkIcmp.tx_pre_kick_us,
                 (int)gMtkIcmp.rx_post_min_us,
                 (unsigned)gMtkIcmp.st_n,
                 (unsigned long long)(gMtkIcmp.st_n ?
                     (gMtkIcmp.st_sum / (uint64_t)gMtkIcmp.st_n) / 1000ULL : 0ULL),
                 (unsigned long long)(gMtkIcmp.st_max / 1000ULL),
                 (unsigned)gMtkIcmp.nost_n,
                 (unsigned long long)(gMtkIcmp.nost_n ?
                     (gMtkIcmp.nost_sum / (uint64_t)gMtkIcmp.nost_n) / 1000ULL : 0ULL),
                 (unsigned long long)(gMtkIcmp.nost_max / 1000ULL));
        hwProp("MtkHwTiming", dg2);
        }
        snprintf(dg2, sizeof(dg2),
                 "n=%u err=%u ackto=%u rts=%u qto=%u ba=%u fixed=%u bw=%u rate=0x%x pid=%u wcid=%u pwr=%u "
                 "tx=%u fail=%u retry=%u sumtx=%u sumretry=%u "
                 "free[pkts=%u msdu=%u drop=%u retry=%u]",
                 (unsigned)fTxsCount, (unsigned)fTxsErr,
                 (unsigned)fTxsAckTo, (unsigned)fTxsRtsTo,
                 (unsigned)fTxsQTo, (unsigned)fTxsBaErr,
                 (unsigned)fTxsFixed, (unsigned)fTxsBw,
                 (unsigned)fTxsRate, (unsigned)fTxsPid,
                 (unsigned)fTxsWcid, (unsigned)fTxsPwr,
                 (unsigned)fTxsTxCnt,
                 (unsigned)fTxsFailCnt, (unsigned)fTxsRetryCnt,
                 (unsigned)fTxsSumTx, (unsigned)fTxsSumRetry,
                 (unsigned)fTxFreePkts, (unsigned)fTxFreeMsdu,
                 (unsigned)fTxFreeDrop, (unsigned)fTxFreeRetry);
        hwProp("MtkTxs", dg2);
        snprintf(dg2, sizeof(dg2),
                 "data=%u,%u,%u,%u,%u,%u,%u,%u,%u mcu=%u,%u,%u,%u,%u,%u,%u,%u,%u",
                 (unsigned)fDataPtype[0], (unsigned)fDataPtype[1],
                 (unsigned)fDataPtype[2], (unsigned)fDataPtype[3],
                 (unsigned)fDataPtype[4], (unsigned)fDataPtype[5],
                 (unsigned)fDataPtype[6], (unsigned)fDataPtype[7],
                 (unsigned)fDataPtype[8],
                 (unsigned)fMcuPtype[0], (unsigned)fMcuPtype[1],
                 (unsigned)fMcuPtype[2], (unsigned)fMcuPtype[3],
                 (unsigned)fMcuPtype[4], (unsigned)fMcuPtype[5],
                 (unsigned)fMcuPtype[6], (unsigned)fMcuPtype[7],
                 (unsigned)fMcuPtype[8]);
        hwProp("MtkPtype", dg2);
    }
    {
        char pg[256];
        snprintf(pg, sizeof(pg),
                 "rpoll[gap=%u age=%u] txsgap=%u pstat[max_small_us=%llu bins=%u/%u/%u/%u]",
                 (unsigned)gMtkIcmp.reply_poll_gap_us,
                 (unsigned)gMtkIcmp.reply_poll_age_us,
                 (unsigned)gMtkIcmp.txs_poll_gap_us,
                 (unsigned long long)(fPollGapMaxS / 1000ULL),
                 (unsigned)fPollGapB1, (unsigned)fPollGapB2,
                 (unsigned)fPollGapB3, (unsigned)fPollGapB4);
        hwProp("MtkPollStat", pg);
    }
    {
        char bg[1024];
        int bl = 0;
        uint32_t k;
        uint32_t start = gMtkBurstHead > 8 ? gMtkBurstHead - 8 : 0;
        bl += snprintf(bg + bl, sizeof(bg) - (size_t)bl, "head=%u", (unsigned)gMtkBurstHead);
        for (k = start; k < gMtkBurstHead; k++) {
            MtkBurstEntry *be = &gMtkBurst[k % MTK_BURST_N];
            if (!be->valid)
                continue;
            if (bl < (int)sizeof(bg) - 96)
                bl += snprintf(bg + bl, sizeof(bg) - (size_t)bl,
                               " %u:%u:%u:%u:%u:%u:%u:%u:%u:%d",
                               (unsigned)be->pid, (unsigned)be->submit_us,
                               (unsigned)be->txs_hw, (unsigned)be->parse_us,
                               (unsigned)be->txdel, (unsigned)be->free_us,
                               (unsigned)be->free_rc, (unsigned)be->dma_us,
                               (unsigned)be->done, (int)be->qidx);
        }
        hwProp("MtkBurst", bg);
    }
    {
        static const uint32_t mb[2] = { 0x820ed000, 0x820fd000 };
        char dg3[640];
        uint32_t fcs0 = (regRead(mb[0] + 0x698) >> 16) & 0xffff;
        uint32_t fcs1 = (regRead(mb[1] + 0x698) >> 16) & 0xffff;
        snprintf(dg3, sizeof(dg3),
                 "b0[fcs=%u ackfail=%u rts=%u rtsfail=%u bafail=%u txatt=%u txsucc=%u rxmpdu=%u] "
                 "b1[fcs=%u ackfail=%u rts=%u rtsfail=%u bafail=%u txatt=%u txsucc=%u rxmpdu=%u]",
                 (unsigned)fcs0,
                 (unsigned)(regRead(mb[0] + 0x520) & 0xffff),
                 (unsigned)(regRead(mb[0] + 0x688) & 0xffff),
                 (unsigned)(regRead(mb[0] + 0x690) & 0xffff),
                 (unsigned)(regRead(mb[0] + 0x518) & 0xffff),
                 (unsigned)regRead(mb[0] + 0x564),
                 (unsigned)regRead(mb[0] + 0x568),
                 (unsigned)regRead(mb[0] + 0x780),
                 (unsigned)fcs1,
                 (unsigned)(regRead(mb[1] + 0x520) & 0xffff),
                 (unsigned)(regRead(mb[1] + 0x688) & 0xffff),
                 (unsigned)(regRead(mb[1] + 0x690) & 0xffff),
                 (unsigned)(regRead(mb[1] + 0x518) & 0xffff),
                 (unsigned)regRead(mb[1] + 0x564),
                 (unsigned)regRead(mb[1] + 0x568),
                 (unsigned)regRead(mb[1] + 0x780));
        hwProp("MtkMib", dg3);
        snprintf(dg3, sizeof(dg3),
                 "rx[wepfail=%u decerr=%u replays=%u dup=%u unenc=%u nowep=%u decap=%u tooshort=%u badver=%u wrongbss=%u nombuf=%u unauth=%u] "
                 "tx[nombuf=%u nonode=%u noauth=%u] ba[tx=%u rx=%u below=%u above=%u slide=%u jump=%u nobuf=%u lost=%u gapto=%u batmo=%u] eapol[key=%u badmic=%u replay=%u]",
                 (unsigned)fIc->ic_stats.is_rx_wepfail,
                 (unsigned)fIc->ic_stats.is_ccmp_dec_errs,
                 (unsigned)fIc->ic_stats.is_ccmp_replays,
                 (unsigned)fIc->ic_stats.is_rx_dup,
                 (unsigned)fIc->ic_stats.is_rx_unencrypted,
                 (unsigned)fIc->ic_stats.is_rx_nowep,
                 (unsigned)fIc->ic_stats.is_rx_decap,
                 (unsigned)fIc->ic_stats.is_rx_tooshort,
                 (unsigned)fIc->ic_stats.is_rx_badversion,
                 (unsigned)fIc->ic_stats.is_rx_wrongbss,
                 (unsigned)fIc->ic_stats.is_rx_nombuf,
                 (unsigned)fIc->ic_stats.is_rx_unauth,
                 (unsigned)fIc->ic_stats.is_tx_nombuf,
                 (unsigned)fIc->ic_stats.is_tx_nonode,
                 (unsigned)fIc->ic_stats.is_tx_noauth,
                 (unsigned)fIc->ic_stats.is_ht_tx_ba_agreements,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_agreements,
                 (unsigned)fIc->ic_stats.is_ht_rx_frame_below_ba_winstart,
                 (unsigned)fIc->ic_stats.is_ht_rx_frame_above_ba_winend,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_window_slide,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_window_jump,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_no_buf,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_frame_lost,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_window_gap_timeout,
                 (unsigned)fIc->ic_stats.is_ht_rx_ba_timeout,
                 (unsigned)fIc->ic_stats.is_rx_eapol_key,
                 (unsigned)fIc->ic_stats.is_rx_eapol_badmic,
                 (unsigned)fIc->ic_stats.is_rx_eapol_replay);
        hwProp("MtkStaStats", dg3);
        snprintf(dg3, sizeof(dg3),
                 "qos=%u nonqos=%u t0=%u t1=%u t2=%u t3=%u t4=%u t5=%u t6=%u t7=%u "
                 "amp[t0=%u t1=%u t2=%u t3=%u t4=%u t5=%u t6=%u t7=%u] "
                 "ackp[n=%u no=%u ne=%u ba=%u] sn[ok=%u dup=%u gap=%u miss=%u back=%u]",
                 (unsigned)fRxQosData, (unsigned)fRxNonQosData,
                 (unsigned)fRxTid[0], (unsigned)fRxTid[1],
                 (unsigned)fRxTid[2], (unsigned)fRxTid[3],
                 (unsigned)fRxTid[4], (unsigned)fRxTid[5],
                 (unsigned)fRxTid[6], (unsigned)fRxTid[7],
                 (unsigned)fRxTidAmpdu[0], (unsigned)fRxTidAmpdu[1],
                 (unsigned)fRxTidAmpdu[2], (unsigned)fRxTidAmpdu[3],
                 (unsigned)fRxTidAmpdu[4], (unsigned)fRxTidAmpdu[5],
                 (unsigned)fRxTidAmpdu[6], (unsigned)fRxTidAmpdu[7],
                 (unsigned)fQosAckPol[0], (unsigned)fQosAckPol[1],
                 (unsigned)fQosAckPol[2], (unsigned)fQosAckPol[3],
                 (unsigned)fSnOk, (unsigned)fSnDup, (unsigned)fSnGap,
                 (unsigned)fSnGapMiss, (unsigned)fSnBack);
        hwProp("MtkRxTid", dg3);
        snprintf(dg3, sizeof(dg3),
                 "otherbss_drop=%u notme_drop=%u rfcr_fix=%u rfcr=%08x/%08x",
                 (unsigned)fRxDropOtherBss, (unsigned)fRxDropNotMe,
                 (unsigned)fRxFiltFixCount,
                 (unsigned)regRead(MT_WF_RFCR(0)),
                 (unsigned)regRead(MT_WF_RFCR(1)));
        hwProp("MtkRxFilter", dg3);
        {
            /* MT7922 MACTIME is per-MPDU on this firmware, not per-PPDU:
             * a new timestamp therefore means a new MPDU, not a new PPDU.
             * Gaps >=60us are the practical PPDU boundary estimate (within
             * an A-MPDU, 4.6KB MPDUs are spaced by their ~43us airtime).
             * Keep the legacy property name, but label fields honestly. */
            uint32_t ppdu60 = fRxAggDeltaB[2] + fRxAggDeltaB[3] + fRxAggDeltaB[4];
            uint32_t ppdu150 = fRxAggDeltaB[3] + fRxAggDeltaB[4];
            snprintf(dg3, sizeof(dg3),
                     "mpdu=%u ts_groups=%u ts_avgx100=%u ts_max=%u ts_same=%u "
                     "ppdu60=%u mppdu60x100=%u ppdu150=%u mppdu150x100=%u "
                     "gap[<25us=%u 25-60us=%u 60-150us=%u 150-400us=%u >=400us=%u] "
                     "vht80_2ss[m0..9]=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u sgi=%u "
                     "vhtother=%u ht=%u legacy=%u amsdup=%u",
                     (unsigned)fRxAggMpdu, (unsigned)fRxAggPpdu,
                     (unsigned)(fRxAggPpdu ? (fRxAggMpdu * 100U / fRxAggPpdu) : 0U),
                     (unsigned)fRxAggMax, (unsigned)fRxAggSameTs,
                     (unsigned)ppdu60,
                     (unsigned)(ppdu60 ? (fRxAggMpdu * 100U / ppdu60) : 0U),
                     (unsigned)ppdu150,
                     (unsigned)(ppdu150 ? (fRxAggMpdu * 100U / ppdu150) : 0U),
                     (unsigned)fRxAggDeltaB[0], (unsigned)fRxAggDeltaB[1],
                     (unsigned)fRxAggDeltaB[2], (unsigned)fRxAggDeltaB[3],
                     (unsigned)fRxAggDeltaB[4],
                     (unsigned)fRxRateVht80_2ss[0], (unsigned)fRxRateVht80_2ss[1],
                     (unsigned)fRxRateVht80_2ss[2], (unsigned)fRxRateVht80_2ss[3],
                     (unsigned)fRxRateVht80_2ss[4], (unsigned)fRxRateVht80_2ss[5],
                     (unsigned)fRxRateVht80_2ss[6], (unsigned)fRxRateVht80_2ss[7],
                     (unsigned)fRxRateVht80_2ss[8], (unsigned)fRxRateVht80_2ss[9],
                     (unsigned)fRxRateVht80_2ssSgi, (unsigned)fRxRateVhtOther,
                     (unsigned)fRxRateHt, (unsigned)fRxRateLegacy,
                     (unsigned)fQosAmsduBit);
            hwProp("MtkRxAgg", dg3);
        }
        snprintf(dg3, sizeof(dg3),
                 "txlat[n=%u avg_us=%llu max_us=%llu] "
                 "b[<1ms=%u <5ms=%u <20ms=%u <100ms=%u <500ms=%u >=500ms=%u]",
                 (unsigned)fTxLatCount,
                 (unsigned long long)(fTxLatCount ?
                     (fTxLatSum / (uint64_t)fTxLatCount) / 1000ULL : 0ULL),
                 (unsigned long long)(fTxLatMax / 1000ULL),
                 (unsigned)fTxLatB[0], (unsigned)fTxLatB[1],
                 (unsigned)fTxLatB[2], (unsigned)fTxLatB[3],
                 (unsigned)fTxLatB[4], (unsigned)fTxLatB[5]);
        hwProp("MtkTxLat", dg3);
        snprintf(dg3, sizeof(dg3),
                 "asm[frames=%u drops=%u cur=%u frags=%u] big=%u maxlen=%u wep=%u "
                 "cr[nokey=%u short=%u pnlen=%u extiv=%u]",
                 (unsigned)fRxAsmFrames, (unsigned)fRxAsmDrops,
                 (unsigned)fRxAsmLen, (unsigned)fRxAsmFrags,
                 (unsigned)fRxBigFrames, (unsigned)fRxMaxLen,
                 (unsigned)(fIc != NULL ? fIc->ic_stats.is_rx_wepfail : 0),
                 (unsigned)gMtkDecFailNoKey, (unsigned)gMtkDecFailShort,
                 (unsigned)gMtkDecFailPnLen, (unsigned)gMtkDecFailExtIv);
        hwProp("MtkRxAsm", dg3);
        {
            char hx2[120], hy2[150], dg4b[480];
            uint32_t k, kn = fRxProtDbgRawN < sizeof(fRxProtDbgRaw) ?
                             fRxProtDbgRawN : (uint32_t)sizeof(fRxProtDbgRaw);
            uint32_t fm = fRxProtDbgFrN < sizeof(fRxProtDbgFr) ?
                          fRxProtDbgFrN : (uint32_t)sizeof(fRxProtDbgFr);
            if (kn > 48) kn = 48;
            for (k = 0; k < kn; k++)
                snprintf(hx2 + k * 2, 3, "%02x", fRxProtDbgRaw[k]);
            hx2[kn * 2] = '\0';
            if (fm > 48) fm = 48;
            for (k = 0; k < fm; k++)
                snprintf(hy2 + k * 2, 3, "%02x", fRxProtDbgFr[k]);
            hy2[fm * 2] = '\0';
            snprintf(dg4b, sizeof(dg4b),
                     "n=%u off=%u len=%u rxd0=%08x rxd1=%08x rxd2=%08x rxd3=%08x rxd4=%08x rxd5=%08x raw=%s fr=%s",
                     (unsigned)fRxProtDbgN, (unsigned)fRxProtDbgOff,
                     (unsigned)fRxProtDbgLen,
                     (unsigned)fRxProtDbgRxd[0], (unsigned)fRxProtDbgRxd[1],
                     (unsigned)fRxProtDbgRxd[2], (unsigned)fRxProtDbgRxd[3],
                     (unsigned)fRxProtDbgRxd[4], (unsigned)fRxProtDbgRxd[5],
                     hx2, hy2);
            hwProp("MtkRxProtDbg", dg4b);
        }
        {
            char hy3[110], dg4c[360];
            uint32_t k, fn = fRxAnyDbgRawN < sizeof(fRxAnyDbgFr) ?
                             fRxAnyDbgRawN : (uint32_t)sizeof(fRxAnyDbgFr);
            if (fn > 48) fn = 48;
            for (k = 0; k < fn; k++)
                snprintf(hy3 + k * 2, 3, "%02x", fRxAnyDbgFr[k]);
            hy3[fn * 2] = '\0';
            snprintf(dg4c, sizeof(dg4c),
                     "n=%u off=%u len=%u rxd0=%08x rxd1=%08x rxd2=%08x rxd3=%08x rxd4=%08x rxd5=%08x fr=%s",
                     (unsigned)fRxAnyDbgN, (unsigned)fRxAnyDbgOff,
                     (unsigned)fRxAnyDbgLen,
                     (unsigned)fRxAnyDbgRxd[0], (unsigned)fRxAnyDbgRxd[1],
                     (unsigned)fRxAnyDbgRxd[2], (unsigned)fRxAnyDbgRxd[3],
                     (unsigned)fRxAnyDbgRxd[4], (unsigned)fRxAnyDbgRxd[5],
                     hy3);
            hwProp("MtkRxAnyDbg", dg4c);
        }
        if (fHwDbg || fSnTrIdx != 0) {
            char dg4d[360];
            uint32_t k, n = fSnTrIdx < 16 ? fSnTrIdx : 16;
            size_t pos = 0;
            pos += (size_t)snprintf(dg4d + pos, sizeof(dg4d) - pos,
                                    "n=%u tr=", (unsigned)fSnTrIdx);
            for (k = 0; k < n && pos + 12 < sizeof(dg4d); k++) {
                uint32_t idx = (fSnTrIdx - n + k) & 15;
                pos += (size_t)snprintf(dg4d + pos, sizeof(dg4d) - pos,
                                        "%u%c%u,", (unsigned)fSnTr[idx],
                                        (fSnTrFl[idx] & 2) ? 'A' : 'S',
                                        (unsigned)(fSnTrFl[idx] & 1));
            }
            hwProp("MtkSnTrace", dg4d);
        }
        {
            char hx[140], dg4[260];
            uint32_t k, kn = fAmsduDbgLen < sizeof(fAmsduDbgRaw) ?
                             fAmsduDbgLen : (uint32_t)sizeof(fAmsduDbgRaw);
            if (kn > 64) kn = 64;
            for (k = 0; k < kn; k++)
                snprintf(hx + k * 2, 3, "%02x", fAmsduDbgRaw[k]);
            hx[kn * 2] = '\0';
            snprintf(dg4, sizeof(dg4),
                     "n=%u len=%u hdr=%u fc=%04x rxd4=%08x rxd2=%08x raw=%s",
                     (unsigned)fAmsduDbgN, (unsigned)fAmsduDbgLen,
                     (unsigned)fAmsduDbgHdr, (unsigned)fAmsduDbgFc,
                     (unsigned)fAmsduDbgRxd4, (unsigned)fAmsduDbgRxd2, hx);
            hwProp("MtkAmsduDbg", dg4);
        }
        {
            char fdg[420], hdg[300], hx2[120], mdg[280];
            int hl = 0, j;
            snprintf(fdg, sizeof(fdg),
                     "fmt[1=%u 2=%u 3=%u] noq=%u errb=%u rxd3a=%u "
                     "l1[seq=%u len=%u rxd2=%08x rxd1=%08x] "
                     "l2[seq=%u len=%u rxd2=%08x rxd1=%08x] "
                     "l3[seq=%u len=%u rxd2=%08x rxd1=%08x]",
                     (unsigned)fAmsduFmt[1], (unsigned)fAmsduFmt[2],
                     (unsigned)fAmsduFmt[3], (unsigned)fAmsduNoQbit,
                     (unsigned)fAmsduErrBit, (unsigned)fAmsduRxd3Bit,
                     (unsigned)fAmsduLastSeq[1], (unsigned)fAmsduLastLen[1],
                     (unsigned)fAmsduLastRxd2[1], (unsigned)fAmsduLastRxd1[1],
                     (unsigned)fAmsduLastSeq[2], (unsigned)fAmsduLastLen[2],
                     (unsigned)fAmsduLastRxd2[2], (unsigned)fAmsduLastRxd1[2],
                     (unsigned)fAmsduLastSeq[3], (unsigned)fAmsduLastLen[3],
                     (unsigned)fAmsduLastRxd2[3], (unsigned)fAmsduLastRxd1[3]);
            hwProp("MtkAmsduFmt", fdg);
            for (j = 0; j < 16; j++) {
                int k = (int)((fAmsduHistIdx + (uint32_t)j) & 15);
                int n = snprintf(hdg + hl, sizeof(hdg) - (size_t)hl,
                                 "%s%u/%u/%u", j ? " " : "",
                                 (unsigned)fAmsduHistSeq[k],
                                 (unsigned)fAmsduHistFmt[k],
                                 (unsigned)fAmsduHistLen[k]);
                if (n <= 0 || (size_t)(hl + n) >= sizeof(hdg))
                    break;
                hl += n;
            }
            hwProp("MtkAmsduHist", hdg);
            {
                uint32_t k, kn = gMtkMicFailRawLen < sizeof(gMtkMicFailRaw) ?
                                 gMtkMicFailRawLen : (uint32_t)sizeof(gMtkMicFailRaw);
                if (kn > 40) kn = 40;
                for (k = 0; k < kn; k++)
                    snprintf(hx2 + k * 2, 3, "%02x", gMtkMicFailRaw[k]);
                hx2[kn * 2] = '\0';
                snprintf(mdg, sizeof(mdg),
                         "n=%u len=%u hdr=%u fc=%04x qos=%04x seq=%u pn=%llx raw=%s",
                         (unsigned)gMtkMicFailN, (unsigned)gMtkMicFailLen,
                         (unsigned)gMtkMicFailHdr, (unsigned)gMtkMicFailFc,
                         (unsigned)gMtkMicFailQos, (unsigned)gMtkMicFailSeq,
                         (unsigned long long)gMtkMicFailPn, hx2);
                hwProp("MtkMicFail", mdg);
            }
        }
        {
            char ndg[420], sdg[320], bdg2[160], rdg[128];
            int j, hl = 0;
            for (j = 0; j < 8; j++) {
                int k = (int)((fNsHistIdx + (uint32_t)j) & 7);
                int n = snprintf(ndg + hl, sizeof(ndg) - (size_t)hl,
                                 "%s%u>%u", j ? " " : "",
                                 (unsigned)(fNsHist[k] >> 8),
                                 (unsigned)(fNsHist[k] & 0xff));
                if (n <= 0 || (size_t)(hl + n) >= sizeof(ndg))
                    break;
                hl += n;
            }
            {
                char h2[360];
                snprintf(h2, sizeof(h2), "hist=%s stuck=%u early=%u run_ms=%llu", ndg,
                         (unsigned)fStuckReconnects,
                         (unsigned)fEarlyRetryCount,
                         (unsigned long long)(fRunTick ?
                             (mach_absolute_time() - fRunTick) / 1000000ULL : 0ULL));
                hwProp("MtkNsHist", h2);
            }
            snprintf(sdg, sizeof(sdg),
                     "deauth=%u(last=%u) disassoc=%u(last=%u) eapol_key=%u badmic=%u replay=%u "
                     "scan_act=%u scan_pas=%u tx_noauth=%u rx_unauth=%u node_to=%u",
                     (unsigned)gMtkDeauthRxN, (unsigned)gMtkLastDeauthReason,
                     (unsigned)gMtkDisassocRxN, (unsigned)gMtkLastDisassocReason,
                     (unsigned)fIc->ic_stats.is_rx_eapol_key,
                     (unsigned)fIc->ic_stats.is_rx_eapol_badmic,
                     (unsigned)fIc->ic_stats.is_rx_eapol_replay,
                     (unsigned)fIc->ic_stats.is_scan_active,
                     (unsigned)fIc->ic_stats.is_scan_passive,
                     (unsigned)fIc->ic_stats.is_tx_noauth,
                     (unsigned)fIc->ic_stats.is_rx_unauth,
                     (unsigned)fIc->ic_stats.is_node_timeout);
            hwProp("MtkRxMgmt", sdg);
            {
                char h3[420], hx[96];
                int l3 = 0;
                for (j = 0; j < 8; j++) {
                    int k = (int)((fNsHistIdx + (uint32_t)j) & 7);
                    uint64_t ns = 0;
                    if (fNsTs[k] != 0)
                        absolutetime_to_nanoseconds(fNsTs[k], &ns);
                    int n = snprintf(h3 + l3, sizeof(h3) - (size_t)l3,
                                     "%s%u>%u@%llu.p%u", j ? " " : "",
                                     (unsigned)(fNsHist[k] >> 8),
                                     (unsigned)(fNsHist[k] & 0xff),
                                     (unsigned long long)(ns / 1000000ULL),
                                     (unsigned)fNsPort[k]);
                    if (n <= 0 || (size_t)(l3 + n) >= sizeof(h3))
                        break;
                    l3 += n;
                }
                hwProp("MtkNsDetail", h3);
                {
                    uint32_t k, kn = gMtkLastDeauthRawLen < sizeof(gMtkLastDeauthRaw) ?
                                     gMtkLastDeauthRawLen : (uint32_t)sizeof(gMtkLastDeauthRaw);
                    if (kn > 32) kn = 32;
                    for (k = 0; k < kn; k++)
                        snprintf(hx + k * 2, 3, "%02x", gMtkLastDeauthRaw[k]);
                    hx[kn * 2] = '\0';
                    snprintf(h3, sizeof(h3),
                             "n=%u reason=%u state=%u len=%u raw=%s now[state=%d qos=%u frames=%u err=%u pair=%d group=%d port=%d ba=%u below=%u]",
                             (unsigned)gMtkDeauthRxN, (unsigned)gMtkLastDeauthReason,
                             (unsigned)gMtkLastDeauthState, (unsigned)gMtkLastDeauthRawLen,
                             hx, (int)fIc->ic_state,
                             (unsigned)fRxQosData, (unsigned)fRxFrames,
                             (unsigned)fRxErrors, (int)fKeyPairValid,
                             (int)fKeyGroupValid,
                             (int)(fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid),
                             (unsigned)(fIc->ic_bss != NULL ? fIc->ic_bss->ni_rx_ba[0].ba_state : 0),
                             (unsigned)fIc->ic_stats.is_ht_rx_frame_below_ba_winstart);
                    hwProp("MtkDeauth", h3);
                }
                {
                    uint32_t k, kn = fRxCtrlBarRawLen < sizeof(fRxCtrlBarRaw) ?
                                     fRxCtrlBarRawLen : (uint32_t)sizeof(fRxCtrlBarRaw);
                    if (kn > 24) kn = 24;
                    for (k = 0; k < kn; k++)
                        snprintf(hx + k * 2, 3, "%02x", fRxCtrlBarRaw[k]);
                    hx[kn * 2] = '\0';
                    snprintf(h3, sizeof(h3),
                             "n=%u bar=%u ba=%u ack=%u rts=%u cts=%u other=%u last[fc=%04x len=%u rxd1=%08x] barraw=%s",
                             (unsigned)fRxCtrlN, (unsigned)fRxCtrlBar,
                             (unsigned)fRxCtrlBa, (unsigned)fRxCtrlAck,
                             (unsigned)fRxCtrlRts, (unsigned)fRxCtrlCts,
                             (unsigned)fRxCtrlOther, (unsigned)fRxCtrlLastFc,
                             (unsigned)fRxCtrlLastLen, (unsigned)fRxCtrlLastRxd1, hx);
                    hwProp("MtkRxCtrl", h3);
                }
            }
            snprintf(bdg2, sizeof(bdg2), "req_bufsz=%u amsdu=%u ssn=%u n=%u",
                     (unsigned)gMtkBaReqBufsz, (unsigned)gMtkBaReqAmsdu,
                     (unsigned)gMtkBaReqSsn, (unsigned)gMtkBaReqN);
            hwProp("MtkBaReq", bdg2);
            snprintf(rdg, sizeof(rdg), "more=%u end=%u widx=%u",
                     (unsigned)fRxRxd3More, (unsigned)fRxRxd3End,
                     (unsigned)fRxWidxLast);
            hwProp("MtkRxMore", rdg);
        }
        {
            char hx[96];
            uint32_t k, kn = fTxFreeRawLen < sizeof(fTxFreeRaw) ? fTxFreeRawLen : (uint32_t)sizeof(fTxFreeRaw);
            if (kn > 32) kn = 32;
            for (k = 0; k < kn; k++)
                snprintf(hx + k * 2, 3, "%02x", fTxFreeRaw[k]);
            hx[kn * 2] = '\0';
            snprintf(dg3, sizeof(dg3), "plen=%u raw=%s", (unsigned)fTxFreeRawLen, hx);
            hwProp("MtkTxFreeRaw", dg3);
        }
        snprintf(dg3, sizeof(dg3),
                 "rx[tcp=%u data=%u bytes=%u inord=%u gap=%u gapb=%u dup=%u dupb=%u ovl=%u flows=%u ws=%u last[seq=%u ack=%u win=%u len=%u]] "
                 "gapx[1452=%u multi=%u other=%u lastd=%u lastp=%u clamp=%u copy=%u] "
                 "deliv[ok=%u dup=%u gap=%u miss=%u back=%u] "
                 "tx[tcp=%u data=%u bytes=%u acks=%u ws=%u winmin=%u winmax=%u winlast=%u lastack=%u]",
                 (unsigned)gMtkTcpRx.frames, (unsigned)gMtkTcpRx.data_frames,
                 (unsigned)gMtkTcpRx.bytes, (unsigned)gMtkTcpRx.in_order,
                 (unsigned)gMtkTcpRx.gap_events, (unsigned)gMtkTcpRx.gap_bytes,
                 (unsigned)gMtkTcpRx.dup_events, (unsigned)gMtkTcpRx.dup_bytes,
                 (unsigned)gMtkTcpRx.overlap_events, (unsigned)gMtkTcpRx.flows,
                 (unsigned)gMtkTcpRx.win_scale,
                 (unsigned)gMtkTcpRx.last_seq, (unsigned)gMtkTcpRx.last_ack,
                 (unsigned)gMtkTcpRx.last_win, (unsigned)gMtkTcpRx.last_len,
                 (unsigned)gMtkTcpRx.gap_dist_1452, (unsigned)gMtkTcpRx.gap_dist_multi,
                 (unsigned)gMtkTcpRx.gap_dist_other, (unsigned)gMtkTcpRx.last_gap_dist,
                 (unsigned)gMtkTcpRx.last_gap_payload, (unsigned)gMtkTcpRx.clamped_len,
                 (unsigned)gMtkTcpRx.copydata_path,
                 (unsigned)gMtkDelivOk, (unsigned)gMtkDelivDup,
                 (unsigned)gMtkDelivGap, (unsigned)gMtkDelivMiss, (unsigned)gMtkDelivBack,
                 (unsigned)gMtkTcpTx.frames, (unsigned)gMtkTcpTx.data_frames,
                 (unsigned)gMtkTcpTx.bytes, (unsigned)gMtkTcpTx.acks,
                 (unsigned)gMtkTcpTx.win_scale,
                 (unsigned)gMtkTcpTx.win_min, (unsigned)gMtkTcpTx.win_max,
                 (unsigned)gMtkTcpTx.win_last, (unsigned)gMtkTcpTx.last_ack);
        hwProp("MtkTcpDiag", dg3);
    }
    if (fEvtRingIdx != fEvtPubIdx) {
        uint32_t idx = fEvtRingIdx;
        uint32_t from = idx > 150 ? idx - 150 : 0;
        size_t off = 0;
        uint32_t i;
        for (i = from; i < idx && off + 100 < sizeof(fEvtPub); i++) {
            const char *s = fEvtRing[i % 192];
            size_t sl = strlen(s);
            if (off + sl + 2 >= sizeof(fEvtPub))
                break;
            memcpy(fEvtPub + off, s, sl);
            off += sl;
            fEvtPub[off++] = '|';
        }
        fEvtPub[off] = '\0';
        hwProp("MtkEvtLog", fEvtPub);
        fEvtPubIdx = idx;
    }
}
#endif /* MTK_DIAG */

/* Polled stand-in for mwx_intr(): acknowledge pending WFDMA status bits and
 * MCU_CMD notifications even though HOST_INT_ENA is masked (no ISR). */
void MtkMwx::
pollIrqAck()
{
    uint32_t sta = regRead(MT_WFDMA0_HOST_INT_STA);

    if (sta != 0 && sta != 0xffffffffU) {
        fLastHostIntSta = sta;
        regWrite(MT_WFDMA0_HOST_INT_STA, sta);
        uint32_t mcuIrqBit = (fHwType == MWX_HW_MT7925) ?
            MWX7925_INT_MCU_CMD : MT_INT_MCU_CMD;
        if (sta & mcuIrqBit) {
            uint32_t cmd = regRead(MT_MCU_CMD);
            if (cmd != 0 && cmd != 0xffffffffU) {
                if ((cmd & (MT_MCU_CMD_STOP_DMA |
                            MT_MCU_CMD_STOP_DMA_FW_RELOAD)) &&
                    !fCrashPending && fFwLoaded && fDmaInited &&
                    !fInReinit && !fSuspended) {
                    fCrashPending = true;
                    fCrashReason = 2;
                    noteEvent("FW SER mcmd=%08x st=%u", cmd,
                              fIc ? (unsigned)fIc->ic_state : 9u);
                }
                fLastMcuCmd = cmd;
                regWrite(MT_MCU_CMD, cmd);
            }
        }
    }
}

/* Deliver a pending OS link-down notification from the poll thread.  SCAN
 * transitions under WCL bypass proto ieee80211_newstate (which normally calls
 * ieee80211_set_link_state(DOWN)); if a leave/abort drops an active link to
 * SCAN in the 10s post-deauth fast path, notify IO80211/airportd here so they
 * do not stay "associated" with no data path. */
void MtkMwx::
processPendingLinkDown(void)
{
    if (!fLinkDownPending)
        return;
    fLinkDownPending = false;
    if (fIc == NULL)
        return;
    if (fIc->ic_if.if_link_state == LINK_STATE_UP) {
        noteEvent("LINKDOWN pending st=%u", (unsigned)fIc->ic_state);
        ieee80211_set_link_state(fIc, LINK_STATE_DOWN);
    }
}

/*
 * P10-4c: MT7925 top-level RX/scan/join poll.  Drains the Connac3 MCU ring
 * (mcuPollRx) and RX data ring (mwx7925PollRxScan -> mwx7925HandleRxPacket),
 * then runs the WCL scan state machine (fScanPending -> scanStartAsync ->
 * mcuHwScanChans -> mwx7925ScanStartEx; scan-done -> ieee80211_end_scan),
 * bgscan, join watchdog, stuck-port recovery and deferred net80211 state
 * transitions.  No Connac2 registers/commands are touched on this path.
 */
int MtkMwx::
pollRxMt7925()
{
    int work = 0;
    char dg[180];

    if (fHwType != MWX_HW_MT7925 || !fFwLoaded || !fDmaInited ||
        fIc == NULL)
        return 0;
    fPollTicks++;
    if (fCrashPending) {
        /* P10-4e: mirror the Connac2 recovery scheduling (thread_call runs
         * serviceCrashRecovery -> hwReinitFull MT7925 branch -> WCL reset). */
        uint64_t now = mach_absolute_time();
        if (fLastRecoverTick == 0 ||
            now - fLastRecoverTick >= 3000000000ULL) {
            if (fRecoverCall == NULL)
                fRecoverCall = thread_call_allocate(mtkRecoverThread,
                                                    (thread_call_param_t)this);
            if (fRecoverCall != NULL) {
                fRecoverScheduled = true;
                fLastRecoverTick = now;
                thread_call_enter(fRecoverCall);
            }
        }
        return 0;
    }
    processPendingLinkDown();
    work += mcuPollRx();
    work += mwx7925PollRxScan();
    pollIrqAck();
    if (fMt7925AmsduActive && fMt7925AmsduTick != 0 &&
        mach_absolute_time() - fMt7925AmsduTick > 10000000ULL)
        mwx7925FlushTransAmsdu();
    if (fInReinit)
        return 0;
    if (fScanRestartReq && fScanActive) {
        fScanRestartReq = false;
        if (fMcuCoredump == 0)
            (void)mcuHwScanCancel();
        fScanActive = false;
        fScanPolls = 0;
        fScanStartTick = 0;
        fScanDoneCount = 0;
        fScanDoneEid = 0;
        fScanPending = true;
    }
    if (fScanActive) {
        fScanPolls++;
        if (fScanDoneCount > 0 ||
            (fScanStartTick != 0 &&
             mach_absolute_time() - fScanStartTick > 6000000000ULL)) {
            int done = fScanDoneCount > 0;
            bool fast = fScanTargetOnly;
            fScanActive = false;
            fScanTargetOnly = false;
            fScanFastDone = fast;
            fScanIdleTick = mach_absolute_time();
            fMt7925ScanActive = false;
            if (fMcuCoredump == 0)
                (void)mcuHwScanCancel();
            if (done)
                fScanAsyncDone++;
            else
                fScanAsyncTimeout++;
            snprintf(dg, sizeof(dg),
                     "mt7925 runs=%u done=%u timeout=%u iters=%u inj=%u fail=%u fast=%d",
                     (unsigned)fScanAsyncRuns, (unsigned)fScanAsyncDone,
                     (unsigned)fScanAsyncTimeout, (unsigned)fScanPolls,
                     (unsigned)fRxInjected, (unsigned)fRxInjectFail,
                     fast ? 1 : 0);
            hwProp("MtkScanAsync", dg);
            hwProp("MtkScanDone", done ? "ok (async mt7925)" :
                                    "unavailable:timeout");
            reportRxTxProps();
            if (fIc->ic_state == IEEE80211_S_SCAN && fMcuCoredump == 0)
                ieee80211_end_scan(&fIc->ic_if);
        }
    } else if (fScanPending) {
        fScanPending = false;
        scanStartAsync(fIc);
    }
#ifdef AIRPORT_WCL
    if (fIc->ic_state == IEEE80211_S_SCAN &&
        fIc->ic_des_esslen > 0 && fIc->ic_wcl_join_requested &&
        !fScanActive && !fScanPending && !fPendingNsValid && !fInNewState &&
        fMcuCoredump == 0 && fScanIdleTick != 0 &&
        mach_absolute_time() - fScanIdleTick > 10000000000ULL) {
        fScanIdleTick = mach_absolute_time();
        fScanWatchdogCount++;
        fScanFastPending = false;
        fScanRestartReq = false;
        fScanTargetOnly = false;
        fScanFastDone = false;
        noteEvent("SCAN wd #%u", (unsigned)fScanWatchdogCount);
        fScanPending = true;
    }
#endif
    if (fBgScanReq) {
        fBgScanReq = 0;
        if (fIc->ic_state == IEEE80211_S_RUN &&
            !fScanActive && !fBgScanActive) {
            bool roam = ((fIc->ic_flags & IEEE80211_F_BGSCAN) != 0 &&
                         (fIc->ic_flags & IEEE80211_F_DISABLE_BG_AUTO_CONNECT) == 0);
            bool use_subset = (!roam && fBgScanNchan > 0);
            uint16_t dwell = 60;
#ifdef AIRPORT_WCL
            if (fIc->ic_wcl_scan_requested &&
                fIc->ic_wcl_scan_away_time_ms > 0 &&
                fIc->ic_wcl_scan_away_time_ms < dwell) {
                dwell = (uint16_t)(fIc->ic_wcl_scan_away_time_ms < 44 ?
                                   44 : fIc->ic_wcl_scan_away_time_ms);
            }
#endif
            int rs = use_subset ?
                mcuHwScanChans(fIc, fBgScanCh, fBgScanBand, fBgScanNchan, dwell) :
                mcuHwScanChans(fIc, NULL, NULL, 0, dwell);
            if (rs == 0) {
                char bgs[144];
                fBgScanActive = 1;
                fBgScanRoam = roam ? 1 : 0;
                fBgScanTick = mach_absolute_time();
                fScanDoneCount = 0;
                fScanDoneEid = 0;
                fBgScanRuns++;
                snprintf(bgs, sizeof(bgs),
                         "mt7925 runs=%u done=%u to=%u skip=%u roam=%d chan=%d dwell=%u",
                         (unsigned)fBgScanRuns, (unsigned)fBgScanDone,
                         (unsigned)fBgScanTimeout, (unsigned)fBgScanSkips,
                         fBgScanRoam,
                         use_subset ? fBgScanNchan : 0,
                         (unsigned)dwell);
                hwProp("MtkBgScan", bgs);
            } else {
                fIc->ic_flags &= ~(IEEE80211_F_BGSCAN |
                                   IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
            }
        } else if (fIc->ic_flags & IEEE80211_F_BGSCAN) {
            fIc->ic_flags &= ~(IEEE80211_F_BGSCAN |
                               IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
        }
    }
    if (fBgScanActive && !fScanActive) {
        bool bdone = fScanDoneCount > 0;
        bool bto = !bdone && fBgScanTick != 0 &&
                   mach_absolute_time() - fBgScanTick > 8000000000ULL;
        if (bdone || bto) {
            if (bdone)
                fBgScanDone++;
            else
                fBgScanTimeout++;
            if (!bdone && fMcuCoredump == 0)
                (void)mcuHwScanCancel();
            {
                char bgs[128];
                snprintf(bgs, sizeof(bgs),
                         "mt7925 end done=%d runs=%u ok=%u to=%u skip=%u roam=%d state=%s",
                         bdone ? 1 : 0, (unsigned)fBgScanRuns,
                         (unsigned)fBgScanDone, (unsigned)fBgScanTimeout,
                         (unsigned)fBgScanSkips, fBgScanRoam,
                         ieee80211_state_name[fIc->ic_state]);
                hwProp("MtkBgScan", bgs);
            }
            if (fIc->ic_state == IEEE80211_S_RUN &&
                (fIc->ic_flags & IEEE80211_F_BGSCAN))
                ieee80211_end_scan(&fIc->ic_if);
            else if (fIc->ic_flags & IEEE80211_F_BGSCAN)
                fIc->ic_flags &= ~IEEE80211_F_BGSCAN;
            fBgScanActive = 0;
            fBgScanEndTick = mach_absolute_time();
            fMt7925ScanActive = false;
            reportRxTxProps();
        }
    }
    if (fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
        fIc->ic_bss->ni_port_valid) {
        fStuckDirectTried = false;
        fEarlyRetryCount = 0;
        fPmWakeSession = false;
        fEverConnected = true;
    }
    if (fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
        !fIc->ic_bss->ni_port_valid &&
        (fIc->ic_flags & IEEE80211_F_RSNON) &&
        !fScanActive && !fScanPending && !fPendingNsValid && !fInNewState &&
        fRunTick != 0 && fMcuCoredump == 0) {
        uint64_t snw = mach_absolute_time();
        if (snw - fRunTick > 5000000000ULL &&
            (fStuckTick == 0 || snw - fStuckTick > 5000000000ULL)) {
            fStuckTick = snw;
            noteEvent("STUCK #%u direct=%u state=%u",
                      (unsigned)(fStuckReconnects + 1),
                      fStuckDirectTried ? 1u : 0u,
                      (unsigned)fIc->ic_state);
            fStuckReconnects++;
            fReconnecting = true;
            fAuthTestDone = false;
            fAuthTestTries = 0;
            fAuthRetryTick = 0;
            if (!fStuckDirectTried) {
                fStuckDirectTried = true;
                ieee80211_new_state(fIc, IEEE80211_S_AUTH,
                                    IEEE80211_FC0_SUBTYPE_DEAUTH);
            } else {
                fStuckDirectTried = false;
                ieee80211_new_state(fIc, IEEE80211_S_SCAN, -1);
            }
        }
    }
    /* P10-4d: TX BA originator auto-setup + queued add/stop requests
     * (same flow as the Connac2 poll path; mcuTxBaUpdate has an MT7925
     * STA_REC_BA branch). */
    if (fTxBaEnable && fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
        fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid &&
        (fIc->ic_caps & IEEE80211_C_TX_AMPDU) &&
        (fIc->ic_flags & IEEE80211_F_RSNON) &&
        (fIc->ic_bss->ni_flags & IEEE80211_NODE_HT) &&
        (fIc->ic_bss->ni_flags & IEEE80211_NODE_QOS) &&
        (fIc->ic_bss->ni_rsnprotos & IEEE80211_PROTO_RSN) &&
        !fInNewState && !fPendingNsValid && !fScanActive && !fScanPending &&
        fMcuCoredump == 0) {
        if (!fTxBaPortSeen) {
            struct ieee80211_node *bni = fIc->ic_bss;
            fTxBaPortSeen = 1;
            if (bni->ni_tx_ba[EDCA_AC_BE].ba_state == IEEE80211_BA_INIT) {
                timeout_del(&bni->ni_addba_req_to[EDCA_AC_BE]);
                bni->ni_addba_req_intval[EDCA_AC_BE] = 0;
                ieee80211_node_trigger_addba_req(bni, EDCA_AC_BE);
            }
        }
    } else if (fIc != NULL &&
               (fIc->ic_state != IEEE80211_S_RUN || fIc->ic_bss == NULL ||
                !fIc->ic_bss->ni_port_valid)) {
        fTxBaPortSeen = 0;
    }
    {
        int tbt;
        char tbg[128];
        for (tbt = 0; tbt < 8; tbt++) {
            if (!fTxBaStopReq[tbt])
                continue;
            fTxBaStopReq[tbt] = 0;
            {
                int rv = mcuTxBaUpdate((uint8_t)tbt, false, 0, 0);
                fTxBaActive[tbt] = 0;
                snprintf(tbg, sizeof(tbg),
                         "op=stop tid=%d ssn=%u win=%u active=0 rv=%d st=0x%x",
                         tbt, (unsigned)fTxBaLastSsn,
                         (unsigned)fTxBaLastWin, rv,
                         (unsigned)fTxBaLastSt);
                hwProp("MtkTxBa", tbg);
            }
        }
        for (tbt = 0; tbt < 8; tbt++) {
            int rv;
            if (!fTxBaActReq[tbt])
                continue;
            fTxBaActReq[tbt] = 0;
            rv = mcuTxBaUpdate((uint8_t)tbt, true, fTxBaReqSsn[tbt],
                               fTxBaReqWin[tbt]);
            fTxBaActive[tbt] = (rv == 0) ? 1 : 0;
            snprintf(tbg, sizeof(tbg),
                     "op=start tid=%d ssn=%u win=%u active=%d rv=%d st=0x%x",
                     tbt, (unsigned)fTxBaReqSsn[tbt],
                     (unsigned)fTxBaReqWin[tbt], fTxBaActive[tbt], rv,
                     (unsigned)fTxBaLastSt);
            hwProp("MtkTxBa", tbg);
        }
    }
    /* P10-4m/4r: apply a country change (OS setCOUNTRY_CODE or AP Country
     * IE) once no scan/join transition is in flight.  P10-4r also allows
     * IEEE80211_S_INIT so an OS/WCL country set before the first scan takes
     * effect right away; otherwise wait for RUN with the port open
     * (WTLWireless countryService ordering). */
    if (fMt7925CountryPending && !fScanActive && !fScanPending &&
        !fBgScanActive && !fInNewState && !fPendingNsValid &&
        fMcuCoredump == 0 && fScanReady &&
        (fIc->ic_state == IEEE80211_S_INIT ||
         (fIc->ic_state == IEEE80211_S_RUN && fIc->ic_bss != NULL &&
          fIc->ic_bss->ni_port_valid))) {
        bool ctryInit = (fIc->ic_state == IEEE80211_S_INIT);
        char ccSel[3];
        const char *src = "default";
        fMt7925CountryPending = false;
        mwx7925CountrySelect(ccSel, &src);
        if (memcmp(ccSel, fMt7925Country, 2) != 0) {
            int rvD = mwx7925DomainSetup(ccSel);
            (void)mwx7925PwrSetup();
            memcpy(fMt7925Country, ccSel, 3);
            fMt7925CountryChanges++;
            snprintf(dg, sizeof(dg),
                     "cc=%s src=%s fcc=%d dom=%d when=%s changes=%u",
                     ccSel, src,
                     mwx7925PwrFccCountry((const uint8_t *)ccSel) ? 1 : 0,
                     rvD, ctryInit ? "init" : "run",
                     (unsigned)fMt7925CountryChanges);
            hwProp("MtkMt7925Country", dg);
        }
    }
    if (fPendingNsValid && !fInNewState) {
        int pns = fPendingNs;
        int parg = fPendingNsArg;
        fPendingNsValid = false;
        handleNewState(fIc, pns, parg);
    }
    return work;
}

int MtkMwx::
pollRx()
{
    int work;

    if (!fFwLoaded || !fDmaInited || fIc == NULL)
        return 0;
    if (fInReinit)
        return 0;
    if (fHwType == MWX_HW_MT7925)
        return pollRxMt7925();
#ifdef MTK_DIAG
    {
        uint64_t now = mach_absolute_time();
        if (fLastPollTick != 0) {
            uint64_t gap = now > fLastPollTick ? now - fLastPollTick : 0;
            fPollGapLast = gap;
            if (gap > fPollGapMax)
                fPollGapMax = gap;
            if (gap < 100000000ULL)
                fPollGapAvg = fPollGapAvg ? (fPollGapAvg * 7 + gap) / 8 : gap;
            if (gap < 20000000ULL) {
                if (gap > fPollGapMaxS)
                    fPollGapMaxS = gap;
                if (gap <= 2500000ULL)
                    fPollGapB1++;
                else if (gap <= 4000000ULL)
                    fPollGapB2++;
                else if (gap <= 8000000ULL)
                    fPollGapB3++;
                else
                    fPollGapB4++;
            } else {
                fPollGapBig++;
            }
        }
        fLastPollTick = now;
    }
#endif
    fPollTicks++;
    if (fDmasdState) {
        uint64_t dn = mach_absolute_time();
        if (dn >= fDmasdTick && dn - fDmasdTick > 15000000000ULL) {
            char ag[192];
            regWrite(MT_WFDMA0_GLO_CFG_EXT0, fDmasdSaveExt0);
            regWrite(MT_DMASHDL_SW_CONTROL, fDmasdSaveSw);
            fDmasdState = 0;
            fDmasdTick = 0;
            snprintf(ag, sizeof(ag),
                     "dmashdl auto-revert ext0=%08x sw=%08x now ext0=%08x sw=%08x",
                     (unsigned)fDmasdSaveExt0, (unsigned)fDmasdSaveSw,
                     (unsigned)regRead(MT_WFDMA0_GLO_CFG_EXT0),
                     (unsigned)regRead(MT_DMASHDL_SW_CONTROL));
            hwProp("MtkDmasd", ag);
            XYLog("%s: %s\n", __FUNCTION__, ag);
        }
    }
    if (fArbAcState) {
        uint64_t an = mach_absolute_time();
        if (an >= fArbAcTick && an - fArbAcTick > 15000000000ULL) {
            char ag[192];
            regWrite(MT_ARB_AC_MODE(0), fArbAcSave[0]);
            regWrite(MT_ARB_AC_MODE(1), fArbAcSave[1]);
            fArbAcState = 0;
            fArbAcTick = 0;
            snprintf(ag, sizeof(ag),
                     "arbacmode auto-revert saved b1=%08x b0=%08x now b1=%08x b0=%08x",
                     (unsigned)fArbAcSave[1], (unsigned)fArbAcSave[0],
                     (unsigned)regRead(MT_ARB_AC_MODE(1)),
                     (unsigned)regRead(MT_ARB_AC_MODE(0)));
            hwProp("MtkArbAcMode", ag);
            XYLog("%s: %s\n", __FUNCTION__, ag);
        }
    }
    if (fGloState) {
        uint64_t gn = mach_absolute_time();
        if (gn >= fGloTick && gn - fGloTick > 15000000000ULL) {
            char ag[160];
            regWrite(MT_WFDMA0_GLO_CFG, fGloSave);
            fGloState = 0;
            fGloTick = 0;
            snprintf(ag, sizeof(ag),
                     "glocfg auto-revert saved=%08x now=%08x",
                     (unsigned)fGloSave,
                     (unsigned)regRead(MT_WFDMA0_GLO_CFG));
            hwProp("MtkGloCfg", ag);
            XYLog("%s: %s\n", __FUNCTION__, ag);
        }
    }
    {
        uint64_t rn = mach_absolute_time();
        for (int ri = 0; ri < 4; ri++) {
            if (fRegWrState[ri] && rn >= fRegWrTick[ri] &&
                rn - fRegWrTick[ri] > 8000000000ULL) {
                char ag[160];
                regWrite(fRegWrAddr[ri], fRegWrSave[ri]);
                fRegWrState[ri] = 0;
                fRegWrTick[ri] = 0;
                snprintf(ag, sizeof(ag),
                         "write auto-revert addr=%08x saved=%08x now=%08x",
                         (unsigned)fRegWrAddr[ri], (unsigned)fRegWrSave[ri],
                         (unsigned)regRead(fRegWrAddr[ri]));
                hwProp("MtkRegWrite", ag);
                XYLog("%s: %s\n", __FUNCTION__, ag);
            }
        }
    }
    /* Self-heal AGG PCR1: firmware/mac_enable/channel-switch paths can reset
     * it to 0x1 (~2.3 ms TX stall per PPDU).  Skip while an MTRW experiment
     * has this exact register active so live A/B tests are not disturbed. */
    if (fMacInited && fFwLoaded && fMcuCoredump == 0) {
        uint64_t rn = mach_absolute_time();
        if (fRtsCheckTick == 0 || rn - fRtsCheckTick > 2000000000ULL) {
            bool skip = false;
            uint32_t pcr1;
            int ri;
            fRtsCheckTick = rn;
            for (ri = 0; ri < 4; ri++)
                if (fRegWrState[ri] &&
                    fRegWrAddr[ri] == MT_AGG_PCR0(1, 1))
                    skip = true;
            pcr1 = regRead(MT_AGG_PCR0(1, 1));
            if (!skip && pcr1 != MT_AGG_PCR1_RTS_OFF_VAL) {
                char ag[128];
                regWrite(MT_AGG_PCR0(1, 1), MT_AGG_PCR1_RTS_OFF_VAL);
                regWrite(MT_AGG_PCR0(0, 1), MT_AGG_PCR1_RTS_OFF_VAL);
                fRtsFixCount++;
                snprintf(ag, sizeof(ag),
                         "watchdog old=%08x now=%08x fixes=%u",
                         (unsigned)pcr1,
                         (unsigned)regRead(MT_AGG_PCR0(1, 1)),
                         (unsigned)fRtsFixCount);
                hwProp("MtkRtsThresh", ag);
                XYLog("%s: %s\n", __FUNCTION__, ag);
            }
        }
    }
    /* RFCR relax watchdog: firmware scans/channel switches can restore
     * DROP_OTHER_UC/TIM (bit18/19) behind our back, which drops unicast
     * replies to the private MAC while beacons/multicast still arrive.
     * Re-clear the init relax mask while joining/associated. */
    if (fIc != NULL && fFwLoaded && fMcuCoredump == 0 &&
        fIc->ic_state >= IEEE80211_S_AUTH) {
        uint64_t fn = mach_absolute_time();
        if (fRxFiltCheckTick == 0 || fn - fRxFiltCheckTick > 1000000000ULL) {
            fRxFiltCheckTick = fn;
            uint32_t r0 = regRead(MT_WF_RFCR(0));
            uint32_t r1 = regRead(MT_WF_RFCR(1));
            /* Only DROP_OTHER_UC/TIM indicate the firmware restored the
             * scan-time filter; DROP_OTHER_BEACON (bit11) is expected in
             * RUN and is deliberately left alone. */
            /* Desired RUN filter: DROP_OTHER_UC=1 (hardware drop other-client
             * unicast), all relax drop bits cleared (incl. TIM/other-BSS/mcast/
             * bcast; + AWDL A2/A3/mcast-filtered when armed). During AUTH/ASSOC
             * keep DROP_OTHER_UC cleared so join responses always arrive. */
            const bool running = (fIc->ic_state == IEEE80211_S_RUN) &&
                fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid;
            const uint32_t relax = mtkRfcrRelaxMask();
            const uint32_t wantSet = running ? 0x00040000U : 0U;
            const uint32_t clearBits = running ? (relax & ~0x00040000U) : (relax | 0x00040000U);
            const uint32_t fixMask = wantSet | clearBits;
            bool needFix = false;
            if (r0 != 0)
                needFix |= ((r0 & clearBits) != 0) || ((r0 & wantSet) != wantSet);
            if (r1 != 0)
                needFix |= ((r1 & clearBits) != 0) || ((r1 & wantSet) != wantSet);
            if (needFix) {
                char ag[160];
                regRmw(MT_WF_RFCR(0), wantSet, fixMask);
                regRmw(MT_WF_RFCR(1), wantSet, fixMask);
                fRxFiltFixCount++;
                snprintf(ag, sizeof(ag),
                         "relax state=%d old=%08x/%08x now=%08x/%08x fixes=%u",
                         (int)fIc->ic_state, (unsigned)r0, (unsigned)r1,
                         (unsigned)regRead(MT_WF_RFCR(0)),
                         (unsigned)regRead(MT_WF_RFCR(1)),
                         (unsigned)fRxFiltFixCount);
                if (fRxFiltFixCount <= 8 || (fRxFiltFixCount & 15) == 0)
                    hwProp("MtkRxFilt", ag);
            }
        }
    }
    pollIrqAck();
#ifdef MTK_DIAG
    {
        uint64_t pt0 = mach_absolute_time();
        int mw, rw;
        uint64_t pt1, pt2, pd;
        mw = mcuPollRx();
        pt1 = mach_absolute_time();
        rw = rxPollDataRing();
        pt2 = mach_absolute_time();
        work = mw + rw;
        pd = pt1 - pt0;
        if (pd > fPollMcuDurMax)
            fPollMcuDurMax = pd;
        pd = pt2 - pt1;
        if (pd > fPollRxDurMax)
            fPollRxDurMax = pd;
        pd = pt2 - pt0;
        if (pd > fPollDurMax)
            fPollDurMax = pd;
    }
#else
    work = mcuPollRx() + rxPollDataRing();
#endif
    if (fInReinit || fRecoverScheduled)
        return 0;
    if (fCrashPending) {
        uint64_t now = mach_absolute_time();
        if (fLastRecoverTick == 0 ||
            now - fLastRecoverTick >= 3000000000ULL) {
            if (fRecoverCall == NULL)
                fRecoverCall = thread_call_allocate(mtkRecoverThread,
                                                    (thread_call_param_t)this);
            if (fRecoverCall != NULL) {
                fRecoverScheduled = true;
                fLastRecoverTick = now;
                thread_call_enter(fRecoverCall);
            }
        }
        return 0;
    }
    processPendingLinkDown();
    if (fCountryUpdated) {
        char cg[96];
        fCountryUpdated = 0;
        snprintf(cg, sizeof(cg), "cc=%s src=%u n=%u hits=%u",
                 fCountryIE[0] ? fCountryIE : "00",
                 (unsigned)fCountrySrc, (unsigned)fCountryUpdates,
                 (unsigned)fCountryIeHits);
        hwProp("MtkCountry", cg);
        XYLog("%s: %s\n", __FUNCTION__, cg);
        if (fIc != NULL && fIc->ic_event_handler != NULL)
            (*fIc->ic_event_handler)(fIc, IEEE80211_EVT_COUNTRY_CODE_UPDATE, NULL);
    }
    if (fMcuCoredump > 0 && !fCrashReported) {
        char cg[192];
        fCrashReported = true;
        snprintf(cg, sizeof(cg),
                 "cd=%u state=%d scan=%u auth=%u assoc=%u run=%u poll=%u",
                 (unsigned)fMcuCoredump,
                 (int)(fIc != NULL ? fIc->ic_state : -1),
                 (unsigned)fNsScan, (unsigned)fNsAuth, (unsigned)fNsAssoc,
                 (unsigned)fNsRun, (unsigned)fPollTicks);
        hwProp("MtkCrashDiag", cg);
        MTK_ERR("%s: firmware coredump detected: %s\n", __FUNCTION__, cg);
    }
    if (fScanRestartReq && fScanActive && fIc != NULL) {
        fScanRestartReq = false;
        if (fMcuCoredump == 0)
            (void)mcuHwScanCancel();
        fScanActive = false;
        fScanPolls = 0;
        fScanStartTick = 0;
        fScanDoneCount = 0;
        fScanDoneEid = 0;
        fScanPending = true;
    }
    if (fScanActive) {
        fScanPolls++;
        if (fScanDoneCount > 0 ||
            (fScanStartTick != 0 &&
             mach_absolute_time() - fScanStartTick > 6000000000ULL)) {
            int done = fScanDoneCount > 0;
            bool fast = fScanTargetOnly;
            char dg[180];

            fScanActive = false;
            fScanTargetOnly = false;
            fScanFastDone = fast;
            fScanIdleTick = mach_absolute_time();
            if (fMcuCoredump == 0)
                (void)mcuHwScanCancel();
            if (done)
                fScanAsyncDone++;
            else
                fScanAsyncTimeout++;
            snprintf(dg, sizeof(dg),
                     "runs=%u done=%u timeout=%u iters=%u inj=%u fail=%u fast=%d",
                     (unsigned)fScanAsyncRuns, (unsigned)fScanAsyncDone,
                     (unsigned)fScanAsyncTimeout, (unsigned)fScanPolls,
                     (unsigned)fRxInjected, (unsigned)fRxInjectFail,
                     fast ? 1 : 0);
            hwProp("MtkScanAsync", dg);
            hwProp("MtkScanDone", done ? "ok (async)" : "unavailable:timeout");
            reportRxTxProps();
            if (fIc != NULL && fIc->ic_state == IEEE80211_S_SCAN &&
                fMcuCoredump == 0)
                ieee80211_end_scan(&fIc->ic_if);
        }
    } else if (fScanPending) {
        fScanPending = false;
        scanStartAsync(fIc);
    }
    /* Join stall watchdog: if a WCL join is pending in SCAN but no hw scan
     * is active/pending and the state machine has been idle for >10s (the
     * worst-case full scan is ~6s), kick a fresh scan.  This is a safety net
     * for paths where a transition failed silently or the WCL join timer
     * did not fire; it never runs in normal scan/auth/run flows. */
#ifdef AIRPORT_WCL
    if (fIc != NULL && fIc->ic_state == IEEE80211_S_SCAN &&
        fIc->ic_des_esslen > 0 && fIc->ic_wcl_join_requested &&
        !fScanActive && !fScanPending && !fPendingNsValid && !fInNewState &&
        fMcuCoredump == 0 && fScanIdleTick != 0 &&
        mach_absolute_time() - fScanIdleTick > 10000000000ULL) {
        fScanIdleTick = mach_absolute_time();
        fScanWatchdogCount++;
        fScanFastPending = false;
        fScanRestartReq = false;
        fScanTargetOnly = false;
        fScanFastDone = false;
        noteEvent("SCAN wd #%u", (unsigned)fScanWatchdogCount);
        XYLog("%s: join scan watchdog #%u, restarting scan\n", __FUNCTION__,
              (unsigned)fScanWatchdogCount);
        fScanPending = true;
    }
#endif
    /* P8: background scan while associated (net80211 ic_bgscan_start via
     * ieee80211_begin_cache_bgscan).  Beacons/probe responses received
     * during the scan are injected into net80211 in RUN state, rebuilding
     * ic_tree so airportd/CoreWLAN/locationd scan results see nearby APs
     * without leaving the AP. */
    if (fBgScanReq) {
        fBgScanReq = 0;
        if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
            !fScanActive && !fBgScanActive) {
            /* A roaming bgscan (F_BGSCAN with auto-connect allowed) must
             * cover all channels so a better BSS on another channel (e.g.
             * ch44 when currently on ch149) is discovered.  Locationd cache
             * scans keep using the airportd-requested channel subset. */
            bool roam = ((fIc->ic_flags & IEEE80211_F_BGSCAN) != 0 &&
                         (fIc->ic_flags & IEEE80211_F_DISABLE_BG_AUTO_CONNECT) == 0);
            bool use_subset = (!roam && fBgScanNchan > 0);
            uint16_t dwell = 60;
#ifdef AIRPORT_WCL
            /* WCL requests a home/away budget (ms) for associated scans.
             * MT7922 hw_scan_req has no frag/home-TU fields, so approximate
             * by clamping per-channel dwell; keep reference 44 TU floor. */
            if (fIc->ic_wcl_scan_requested &&
                fIc->ic_wcl_scan_away_time_ms > 0 &&
                fIc->ic_wcl_scan_away_time_ms < dwell) {
                dwell = (uint16_t)(fIc->ic_wcl_scan_away_time_ms < 44 ?
                                   44 : fIc->ic_wcl_scan_away_time_ms);
            }
#endif
            int rs = use_subset ?
                mcuHwScanChans(fIc, fBgScanCh, fBgScanBand, fBgScanNchan, dwell) :
                mcuHwScanChans(fIc, NULL, NULL, 0, dwell);
            if (rs == 0) {
                char bgs[144];
                fBgScanActive = 1;
                fBgScanRoam = roam ? 1 : 0;
                fBgScanTick = mach_absolute_time();
                fScanDoneCount = 0;
                fScanDoneEid = 0;
                fBgScanRuns++;
                snprintf(bgs, sizeof(bgs),
                         "start runs=%u done=%u to=%u skip=%u roam=%d chan=%d dwell=%u",
                         (unsigned)fBgScanRuns, (unsigned)fBgScanDone,
                         (unsigned)fBgScanTimeout, (unsigned)fBgScanSkips,
                         fBgScanRoam,
                         use_subset ? fBgScanNchan : 0,
                         (unsigned)dwell);
                hwProp("MtkBgScan", bgs);
                XYLog("%s: bgscan start (run %u)\n", __FUNCTION__,
                      (unsigned)fBgScanRuns);
            } else {
                /* No bgscan is running: clear both the scan marker and the
                 * cache-scan auto-connect disable flag so a failed/aborted
                 * request cannot leave DISABLE_BG_AUTO_CONNECT latched. */
                fIc->ic_flags &= ~(IEEE80211_F_BGSCAN |
                                   IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
                XYLog("%s: bgscan send failed rv=%d\n", __FUNCTION__, rs);
            }
        } else if (fIc != NULL && (fIc->ic_flags & IEEE80211_F_BGSCAN)) {
            /* Queued bgscan could not start (state left RUN or another scan
             * active): clear both flags so roam/cache logic sees a clean
             * state and the next scan is not misclassified as cache-only. */
            fIc->ic_flags &= ~(IEEE80211_F_BGSCAN |
                               IEEE80211_F_DISABLE_BG_AUTO_CONNECT);
        }
    }
    if (fBgScanActive && !fScanActive) {
        bool bdone = fScanDoneCount > 0;
        bool bto = !bdone && fBgScanTick != 0 &&
                   mach_absolute_time() - fBgScanTick > 8000000000ULL;
        if (bdone || bto) {
            if (bdone)
                fBgScanDone++;
            else
                fBgScanTimeout++;
            if (!bdone && fMcuCoredump == 0)
                (void)mcuHwScanCancel();
            {
                char bgs[128];
                snprintf(bgs, sizeof(bgs),
                         "end done=%d runs=%u ok=%u to=%u skip=%u roam=%d state=%s",
                         bdone ? 1 : 0, (unsigned)fBgScanRuns,
                         (unsigned)fBgScanDone, (unsigned)fBgScanTimeout,
                         (unsigned)fBgScanSkips, fBgScanRoam,
                         fIc != NULL ? ieee80211_state_name[fIc->ic_state] : "?");
                hwProp("MtkBgScan", bgs);
                XYLog("%s: bgscan end %s runs=%u ok=%u to=%u\n", __FUNCTION__,
                      bdone ? "ok" : "timeout", (unsigned)fBgScanRuns,
                      (unsigned)fBgScanDone, (unsigned)fBgScanTimeout);
            }
            if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
                (fIc->ic_flags & IEEE80211_F_BGSCAN))
                ieee80211_end_scan(&fIc->ic_if);
            else if (fIc != NULL && (fIc->ic_flags & IEEE80211_F_BGSCAN))
                fIc->ic_flags &= ~IEEE80211_F_BGSCAN;
            /* Clear only after the node tree is final so bgscanBusy()==0
             * guarantees ic_tree is ready for getSCAN_RESULT. */
            fBgScanActive = 0;
            fBgScanEndTick = mach_absolute_time();
            reportRxTxProps();
        }
    }
    /* Stuck-port recovery: if we entered RUN (association completed) but
     * the RSN 4-way handshake never validates the port, net80211 has no
     * timeout in RUN and the link stays dead until a manual toggle.  After
     * 3s without port_valid, first retry AUTH directly (fast; the AUTH
     * transition now also sends a DEAUTH to clear AP-side stale state),
     * and only fall back to a full SCAN if that also stalls. */
    if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
        fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid) {
        fStuckDirectTried = false;
        fEarlyRetryCount = 0;
        fPmWakeSession = false;
        fEverConnected = true;
    }
    if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
        fIc->ic_bss != NULL && !fIc->ic_bss->ni_port_valid &&
        (fIc->ic_flags & IEEE80211_F_RSNON) &&
        !fScanActive && !fScanPending && !fPendingNsValid && !fInNewState &&
        fRunTick != 0 && fMcuCoredump == 0) {
        uint64_t snw = mach_absolute_time();
        /* NOTE: the former early missing-M1 retry (DISASSOC + re-AUTH at
         * RUN+1.2s/2.4s) was removed after real boots showed it rarely
         * cleared the AP stale state (it usually just pushed the AP's
         * DEAUTH r=2 timer out by ~2.5s per failed cycle, adding 2.5-5s to
         * boot).  Let the AP's own ~3.1s DEAUTH arrive and airportd re-join
         * with the 0.27s fast-scan instead; stuck recovery below only
         * handles the case where no AP DEAUTH ever arrives. */
        if (snw - fRunTick > 5000000000ULL &&
            (fStuckTick == 0 || snw - fStuckTick > 5000000000ULL)) {
            fStuckTick = snw;
            noteEvent("STUCK #%u direct=%u state=%u",
                      (unsigned)(fStuckReconnects + 1),
                      fStuckDirectTried ? 1u : 0u,
                      (unsigned)fIc->ic_state);
            fStuckReconnects++;
            fReconnecting = true;
            fAuthTestDone = false;
            fAuthTestTries = 0;
            fAuthRetryTick = 0;
            if (!fStuckDirectTried) {
                fStuckDirectTried = true;
                ieee80211_new_state(fIc, IEEE80211_S_AUTH,
                                    IEEE80211_FC0_SUBTYPE_DEAUTH);
            } else {
                fStuckDirectTried = false;
                ieee80211_new_state(fIc, IEEE80211_S_SCAN, -1);
            }
        }
    }
    if (fPendingNsValid && !fInNewState) {
        int pns = fPendingNs;
        int parg = fPendingNsArg;
        fPendingNsValid = false;
        handleNewState(fIc, pns, parg);
    }
    /* Deferred P4 self-test: Apple80211 may call enable() before it has
     * configured the target SSID/RSN via setASSOCIATE.  Once config appears
     * after a scan, trigger the join here (bounded retries). */
#ifndef AIRPORT_WCL
    if (!fAuthTestDone && (fNsRun == 0 || fReconnecting) &&
        fFwLoaded && fScanReady &&
        !fScanActive && !fScanPending &&
        fMcuCoredump == 0 && fIc != NULL &&
        (fIc->ic_if.if_flags & IFF_UP) &&
        fIc->ic_state <= IEEE80211_S_SCAN &&
        fIc->ic_des_esslen > 0 && !fPendingNsValid && !fInNewState) {
        uint64_t anow = mach_absolute_time();
        if (fAuthTestTries == 0 || anow >= fAuthRetryTick)
            (void)mwxAuthTest(fIc);
    }
#endif
    /* P5 diagnostic/experiment: firmware appears to re-enter a low-power
     * state despite the deep_sleep/PS-profile commands sent at S_AUTH,
     * S_RUN and key install.  Re-assert full power + awake BSS PS state
     * from the top-level poll path (deferred so we never issue synchronous
     * MCU waits while net80211 is mid-transition). */
    if (fPsReassert && fFwLoaded && fMcuCoredump == 0 && fIc != NULL &&
        fIc->ic_state == IEEE80211_S_RUN && !fInNewState &&
        !fPendingNsValid && !fScanActive && !fScanPending) {
        bool oldInject = fInjectRx;
        fPsReassert = false;
        fInjectRx = false;
        (void)mcuSetDeepSleep(0);
        (void)mcuSetPsProfile(0);
        (void)mcuUniBssPs(0);
        fInjectRx = oldInject;
        fPsReassertCount++;
    }
    /* TX BA (originator) auto-setup: once the port is authorized after
     * association, request ADDBA immediately instead of waiting for the
     * 1 s net80211 timer (which only arms on the first QoS data frame).
     * Linux mt7921 negotiates TX A-MPDU right after association. */
    if (fTxBaEnable && fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
        fIc->ic_bss != NULL && fIc->ic_bss->ni_port_valid &&
        (fIc->ic_caps & IEEE80211_C_TX_AMPDU) &&
        (fIc->ic_flags & IEEE80211_F_RSNON) &&
        (fIc->ic_bss->ni_flags & IEEE80211_NODE_HT) &&
        (fIc->ic_bss->ni_flags & IEEE80211_NODE_QOS) &&
        (fIc->ic_bss->ni_rsnprotos & IEEE80211_PROTO_RSN) &&
        !fInNewState && !fPendingNsValid && !fScanActive && !fScanPending &&
        fMcuCoredump == 0) {
        if (!fTxBaPortSeen) {
            struct ieee80211_node *bni = fIc->ic_bss;
            fTxBaPortSeen = 1;
            if (bni->ni_tx_ba[EDCA_AC_BE].ba_state == IEEE80211_BA_INIT) {
                timeout_del(&bni->ni_addba_req_to[EDCA_AC_BE]);
                bni->ni_addba_req_intval[EDCA_AC_BE] = 0;
                ieee80211_node_trigger_addba_req(bni, EDCA_AC_BE);
            }
        }
    } else if (fIc != NULL &&
               (fIc->ic_state != IEEE80211_S_RUN || fIc->ic_bss == NULL ||
                !fIc->ic_bss->ni_port_valid)) {
        fTxBaPortSeen = 0;
    }
    {
        int tbt;
        char tbg[128];
        for (tbt = 0; tbt < 8; tbt++) {
            if (!fTxBaStopReq[tbt])
                continue;
            fTxBaStopReq[tbt] = 0;
            {
                int rv = mcuTxBaUpdate((uint8_t)tbt, false, 0, 0);
                fTxBaActive[tbt] = 0;
                snprintf(tbg, sizeof(tbg),
                         "op=stop tid=%d ssn=%u win=%u active=0 rv=%d st=0x%x",
                         tbt, (unsigned)fTxBaLastSsn,
                         (unsigned)fTxBaLastWin, rv,
                         (unsigned)fTxBaLastSt);
                hwProp("MtkTxBa", tbg);
                XYLog("%s: %s\n", __FUNCTION__, tbg);
            }
        }
        for (tbt = 0; tbt < 8; tbt++) {
            int rv;
            if (!fTxBaActReq[tbt])
                continue;
            fTxBaActReq[tbt] = 0;
            rv = mcuTxBaUpdate((uint8_t)tbt, true, fTxBaReqSsn[tbt],
                               fTxBaReqWin[tbt]);
            fTxBaActive[tbt] = (rv == 0) ? 1 : 0;
            snprintf(tbg, sizeof(tbg),
                     "op=start tid=%d ssn=%u win=%u active=%d rv=%d st=0x%x",
                     tbt, (unsigned)fTxBaReqSsn[tbt],
                     (unsigned)fTxBaReqWin[tbt], fTxBaActive[tbt], rv,
                     (unsigned)fTxBaLastSt);
            hwProp("MtkTxBa", tbg);
            XYLog("%s: %s\n", __FUNCTION__, tbg);
        }
    }
    if (fDbgReq > 0) {
        int rq = fDbgReq;
        char rg[560];
        fDbgReq = 0;
        if (rq == 1) {
            int rv = mcuUniBssBcnft(fIc, fIc ? fIc->ic_bss : NULL);
            snprintf(rg, sizeof(rg), "bcnft rv=%d st=0x%x", rv,
                     (unsigned)fBssBcnftStatus);
            hwProp("MtkBcnft", rg);
        } else if (rq == 2) {
            struct {
                uint8_t control_ch, center_ch, bw, tx_streams_num, rx_streams;
                uint8_t switch_reason, band_idx, center_ch2;
                uint16_t cac_case;
                uint8_t channel_band, rsv0;
                uint32_t outband_freq;
                uint8_t txpower_drop, ap_bw, ap_center_ch;
                uint8_t rsv1[57];
            } __attribute__((packed)) cq;
            struct ieee80211_channel *chan = (fIc && fIc->ic_bss) ?
                fIc->ic_bss->ni_chan : NULL;
            int rv = EINVAL;
            memset(&cq, 0, sizeof(cq));
            if (chan != NULL) {
                uint8_t nss = (fNicNss >= 1 && fNicNss <= 4) ?
                    (uint8_t)fNicNss : 2;
                cq.control_ch = (uint8_t)ieee80211_mhz2ieee(chan->ic_freq,
                                                            chan->ic_flags);
                cq.center_ch = cq.control_ch;
                cq.bw = CMD_CBW_20MHZ;
                if (fIc->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_80 &&
                    chan->ic_center_freq1 != 0) {
                    cq.center_ch = (uint8_t)ieee80211_mhz2ieee(
                        chan->ic_center_freq1, chan->ic_flags);
                    cq.bw = CMD_CBW_80MHZ;
                } else if (fIc->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_40 &&
                           chan->ic_center_freq1 != 0) {
                    cq.center_ch = (uint8_t)ieee80211_mhz2ieee(
                        chan->ic_center_freq1, chan->ic_flags);
                    cq.bw = CMD_CBW_40MHZ;
                }
                cq.tx_streams_num = nss;
                cq.rx_streams = (uint8_t)((1u << nss) - 1u);
                cq.switch_reason = CH_SWITCH_NORMAL;
                cq.band_idx = 0;
                cq.channel_band = IEEE80211_IS_CHAN_5GHZ(chan) ? 1 : 0;
                rv = mcuSendWait(0x00004eedU, &cq, sizeof(cq), NULL);
            }
            snprintf(rg, sizeof(rg), "rxpath rv=%d ch=%u bw=%u", rv,
                     (unsigned)cq.control_ch, (unsigned)cq.bw);
            hwProp("MtkRxPath", rg);
        } else if (rq == 3) {
            uint8_t buf[192];
            size_t off = sizeof(struct mtk_sta_req_hdr);
            uint16_t tnum = 0, wnum = 0;
            struct mtk_sta_req_hdr *hdr;
            struct mtk_sta_rec_wtbl *wtbl;
            struct mtk_wtbl_generic *gen;
            struct mtk_wtbl_rx *wrx;
            struct mtk_wtbl_hdr_trans *htr;
            uint32_t st = 0;
            int rv = EINVAL;
            memset(buf, 0, sizeof(buf));
            {
            size_t wstart = off;
            wtbl = (struct mtk_sta_rec_wtbl *)mtk_append_tlv(buf, &off,
                sizeof(buf), STA_REC_WTBL, sizeof(*wtbl), &tnum);
            if (wtbl != NULL) {
                wtbl->wlan_idx_lo = MWX_WTBL_RESERVED & 0xff;
                wtbl->operation = WTBL_RESET_AND_SET;
                gen = (struct mtk_wtbl_generic *)mtk_append_tlv(buf, &off,
                    sizeof(buf), WTBL_GENERIC, sizeof(*gen), &wnum);
                if (gen != NULL) {
                    if (fIc && fIc->ic_bss)
                        memcpy(gen->peer_addr, fIc->ic_bss->ni_bssid, 6);
                    gen->muar_idx = 0x0e;
                }
                wrx = (struct mtk_wtbl_rx *)mtk_append_tlv(buf, &off,
                    sizeof(buf), WTBL_RX, sizeof(*wrx), &wnum);
                if (wrx != NULL) {
                    wrx->rca1 = 1; wrx->rca2 = 1; wrx->rv = 1;
                }
                htr = (struct mtk_wtbl_hdr_trans *)mtk_append_tlv(buf, &off,
                    sizeof(buf), WTBL_HDR_TRANS, sizeof(*htr), &wnum);
                if (htr != NULL) {
                    htr->no_rx_trans = 1; htr->to_ds = 1;
                }
                wtbl->tlv_num = htole16(wnum);
                wtbl->h.len = htole16((uint16_t)(off - wstart));
            }
                hdr = (struct mtk_sta_req_hdr *)buf;
                hdr->bss_idx = 0;
                hdr->wlan_idx_lo = MWX_WTBL_RESERVED & 0xff;
                hdr->tlv_num = htole16(tnum);
                hdr->is_tlv_append = 1;
                hdr->muar_idx = 0;
                rv = mcuSendWaitStatus(MCU_UNI_CMD_STA_REC_UPDATE, buf,
                                       off, &st);
            }
            snprintf(rg, sizeof(rg), "bsswtbl rv=%d st=0x%x", rv,
                     (unsigned)st);
            hwProp("MtkBssWtbl", rg);
        } else if (rq == 4) {
            snprintf(rg, sizeof(rg),
                "tcr=%08x cdtr=%08x odtr=%08x icr=%08x icr1=%08x ctcr=%08x trcr=%08x atcr=%08x tfcr=%08x "
                "acr=%08x pcr0=%08x pcr0b=%08x mrcr=%08x at1=%08x at3=%08x "
                "arb=%08x dr0=%08x dr1=%08x fl0=%08x fl1=%08x fl2=%08x fl3=%08x "
                "aq0=%08x aq1=%08x aq2=%08x aq3=%08x mdp0=%08x gloc=%08x ext0=%08x sw=%08x arbm=%08x arbm0=%08x",
                (unsigned)regRead(0x820e4000U), (unsigned)regRead(0x820e40c8U),
                (unsigned)regRead(0x820e40ccU),
                (unsigned)regRead(0x820e4014U), (unsigned)regRead(0x820e4018U),
                (unsigned)regRead(0x820e4114U),
                (unsigned)regRead(0x820e4010U), (unsigned)regRead(0x820e400cU),
                (unsigned)regRead(0x820e40e4U),
                (unsigned)regRead(0x820e2054U), (unsigned)regRead(0x820e2040U),
                (unsigned)regRead(0x820e2044U), (unsigned)regRead(0x820e2068U),
                (unsigned)regRead(0x820e21a4U), (unsigned)regRead(0x820e21a8U),
                (unsigned)regRead(0x820e3000U), (unsigned)regRead(0x820e31e0U),
                (unsigned)regRead(0x820e31e4U), (unsigned)regRead(0x820c03e0U),
                (unsigned)regRead(0x820c03e4U), (unsigned)regRead(0x820c03e8U),
                (unsigned)regRead(0x820c03ecU), (unsigned)regRead(0x820c0500U),
                (unsigned)regRead(0x820c0540U), (unsigned)regRead(0x820c0580U),
                (unsigned)regRead(0x820c05c0U), (unsigned)regRead(0x820cd000U),
                (unsigned)regRead(0xd4208U), (unsigned)regRead(0xd42b0U),
                (unsigned)regRead(0x7c026004U),
                (unsigned)regRead(MT_ARB_AC_MODE(1)),
                (unsigned)regRead(MT_ARB_AC_MODE(0)));
            hwProp("MtkRegDump", rg);
        } else if (rq == 10) {
            uint32_t b;
            for (b = 0; b < 2; b++) {
                uint32_t *sv = &fRegSave[b * 10];
                sv[0] = regRead(MT_TMAC_TFCR0(b));
                sv[1] = regRead(MT_TMAC_TCR0(b));
                sv[2] = regRead(MT_TMAC_TRCR0(b));
                sv[3] = regRead(MT_AGG_PCR0(b, 0));
                sv[4] = regRead(MT_AGG_PCR0(b, 1));
                sv[5] = regRead(MT_AGG_MRCR(b));
                sv[6] = regRead(MT_ARB_DRNGR0(b, 0));
                sv[7] = regRead(MT_ARB_DRNGR0(b, 1));
                sv[8] = regRead(MT_TMAC_ATCR(b));
                sv[9] = regRead(MT_TMAC_ICR0(b));
                {
                    uint32_t n;
                    for (n = 0; n < 4; n++)
                        fAwSave[b * 4 + n] = regRead(MT_AGG_AWSCR0(b, n));
                }
            }
            fRegSaveOk = 1;
            {
                char aw[128];
                snprintf(aw, sizeof(aw),
                         "b1=%08x/%08x/%08x/%08x b0=%08x/%08x/%08x/%08x",
                         (unsigned)fAwSave[4], (unsigned)fAwSave[5],
                         (unsigned)fAwSave[6], (unsigned)fAwSave[7],
                         (unsigned)fAwSave[0], (unsigned)fAwSave[1],
                         (unsigned)fAwSave[2], (unsigned)fAwSave[3]);
                hwProp("MtkAwscr", aw);
            }
            snprintf(rg, sizeof(rg),
                "saved b1[tfcr=%08x tcr=%08x trcr=%08x pcr0=%08x pcr1=%08x mrcr=%08x dr0=%08x dr1=%08x atcr=%08x icr=%08x] "
                "b0[tfcr=%08x tcr=%08x atcr=%08x] aw0..3=%08x/%08x/%08x/%08x at1=%08x at3=%08x",
                (unsigned)fRegSave[10], (unsigned)fRegSave[11],
                (unsigned)fRegSave[12], (unsigned)fRegSave[13],
                (unsigned)fRegSave[14], (unsigned)fRegSave[15],
                (unsigned)fRegSave[16], (unsigned)fRegSave[17],
                (unsigned)fRegSave[18], (unsigned)fRegSave[19],
                (unsigned)fRegSave[0], (unsigned)fRegSave[1],
                (unsigned)fRegSave[8],
                (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                (unsigned)regRead(MT_AGG_AWSCR0(1, 3)),
                (unsigned)regRead(MT_AGG_ATCR1(1)),
                (unsigned)regRead(MT_AGG_ATCR3(1)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 9) {
            uint32_t b;
            if (fRegSaveOk) {
                for (b = 0; b < 2; b++) {
                    uint32_t *sv = &fRegSave[b * 10];
                    regWrite(MT_TMAC_TFCR0(b), sv[0]);
                    regWrite(MT_TMAC_TCR0(b), sv[1]);
                    regWrite(MT_TMAC_TRCR0(b), sv[2]);
                    regWrite(MT_AGG_PCR0(b, 0), sv[3]);
                    regWrite(MT_AGG_PCR0(b, 1), sv[4]);
                    regWrite(MT_AGG_MRCR(b), sv[5]);
                    regWrite(MT_ARB_DRNGR0(b, 0), sv[6]);
                    regWrite(MT_ARB_DRNGR0(b, 1), sv[7]);
                    regWrite(MT_TMAC_ATCR(b), sv[8]);
                    regWrite(MT_TMAC_ICR0(b), sv[9]);
                    {
                        uint32_t n;
                        for (n = 0; n < 4; n++)
                            regWrite(MT_AGG_AWSCR0(b, n), fAwSave[b * 4 + n]);
                    }
                }
                snprintf(rg, sizeof(rg), "restored tfcr=%08x tcr=%08x pcr0=%08x",
                         (unsigned)regRead(MT_TMAC_TFCR0(1)),
                         (unsigned)regRead(MT_TMAC_TCR0(1)),
                         (unsigned)regRead(MT_AGG_PCR0(1, 0)));
            } else {
                snprintf(rg, sizeof(rg), "restore: no saved regs");
            }
            hwProp("MtkRegWr", rg);
        } else if (rq == 11 || rq == 13) {
            uint32_t b;
            for (b = 0; b < 2; b++)
                regWrite(MT_TMAC_TFCR0(b), 0);
            snprintf(rg, sizeof(rg), "tfcr0=0 rb=%08x/%08x",
                     (unsigned)regRead(MT_TMAC_TFCR0(0)),
                     (unsigned)regRead(MT_TMAC_TFCR0(1)));
            hwProp("MtkRegWr", rg);
            if (rq == 13) {
                for (b = 0; b < 2; b++)
                    regRmw(MT_TMAC_TCR0(b), 0, MT_TMAC_TCR0_TBTT_STOP_CTRL);
            }
        } else if (rq == 12) {
            uint32_t b;
            for (b = 0; b < 2; b++)
                regRmw(MT_TMAC_TCR0(b), 0, MT_TMAC_TCR0_TBTT_STOP_CTRL);
            snprintf(rg, sizeof(rg), "tcr0&~bit25 rb=%08x/%08x",
                     (unsigned)regRead(MT_TMAC_TCR0(0)),
                     (unsigned)regRead(MT_TMAC_TCR0(1)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 14) {
            uint32_t b;
            for (b = 0; b < 2; b++) {
                regRmw(MT_AGG_PCR0(b, 0), 0x8000U, 0x3f57U | 0x8000U);
            }
            snprintf(rg, sizeof(rg), "pcr0clr rb=%08x/%08x",
                     (unsigned)regRead(MT_AGG_PCR0(0, 0)),
                     (unsigned)regRead(MT_AGG_PCR0(1, 0)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 15) {
            uint32_t b;
            for (b = 0; b < 2; b++) {
                regRmw(MT_AGG_MRCR(b), 0x01000080U, 0x1f00ffc0U);
            }
            snprintf(rg, sizeof(rg), "mrcr rb=%08x/%08x",
                     (unsigned)regRead(MT_AGG_MRCR(0)),
                     (unsigned)regRead(MT_AGG_MRCR(1)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 16) {
            /* Testmode-style TRCR0 timing checks (mt7915_testmode:
             *   txv_time = ATCR.TXV_TOUT * 50ns; BBP_PROC_TIME = 1500ns;
             *   I2T_CHK  = (slot*1000 - txv - 1500)/50   (slot 9us)
             *   TR2T_CHK = (sifs*1000 - txv - 1500)/50   (sifs 16us)
             * saved by MTWRs / restored by MTWRr). */
            uint32_t b, rb0 = 0, rb1 = 0, ra0 = 0, ra1 = 0;
            for (b = 0; b < 2; b++) {
                uint32_t atcr = regRead(MT_TMAC_ATCR(b));
                int32_t txv_ns = (int32_t)(atcr & MT_TMAC_ATCR_TXV_TOUT_MASK) * 50;
                int32_t i2t = (9000 - txv_ns - 1500) / 50;
                int32_t tr2t = (16000 - txv_ns - 1500) / 50;
                uint32_t val;
                if (i2t < 0) i2t = 0;
                if (i2t > 0x1ff) i2t = 0x1ff;
                if (tr2t < 0) tr2t = 0;
                if (tr2t > 0x1ff) tr2t = 0x1ff;
                val = ((uint32_t)tr2t << 16) | (uint32_t)i2t;
                regWrite(MT_TMAC_TRCR0(b), val);
                if (b == 0) { rb0 = regRead(MT_TMAC_TRCR0(0)); ra0 = atcr; }
                else { rb1 = regRead(MT_TMAC_TRCR0(1)); ra1 = atcr; }
            }
            snprintf(rg, sizeof(rg),
                     "trcr wr rb0=%08x rb1=%08x atcr0=%08x atcr1=%08x",
                     (unsigned)rb0, (unsigned)rb1, (unsigned)ra0,
                     (unsigned)ra1);
            hwProp("MtkRegWr", rg);
        } else if (rq == 17) {
            /* MTWRw: zero AGG_AWSCR0(band,ac) for all ACs/bands (saved by
             * MTWRs, restored by MTWRr) to test whether the non-zero
             * firmware defaults (b1 ac1=0x04102400, ac3=0x04001f40) drive
             * the ~3.4ms TX pre-wait. */
            uint32_t b, n;
            for (b = 0; b < 2; b++)
                for (n = 0; n < 4; n++)
                    regWrite(MT_AGG_AWSCR0(b, n), 0);
            snprintf(rg, sizeof(rg),
                     "awscr=0 rb b1=%08x/%08x/%08x/%08x b0=%08x/%08x/%08x/%08x",
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 3)),
                     (unsigned)regRead(MT_AGG_AWSCR0(0, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(0, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(0, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(0, 3)));
            hwProp("MtkRegWr", rg);
        } else if (rq >= 18 && rq <= 20) {
            /* MTWRn/o/u: partial AWSCR tweak — keep the high 16 bits
             * (enable/scheduler mode) and set the low 16-bit field of the
             * non-zero ACs (AC1/AC3) to 0x1000 / 0x0100 / 0x0000 to test
             * whether the low field encodes the ~3.2ms TX pre-wait timer
             * (defaults 0x2400/0x1f40 ~= 8000-9216 at 0.4us units).
             * Originals saved by MTWRs, restored by MTWRr. */
            uint32_t lo = (rq == 18) ? 0x1000U :
                          ((rq == 19) ? 0x0100U : 0U);
            uint32_t b, n;
            for (b = 0; b < 2; b++) {
                for (n = 0; n < 4; n++) {
                    uint32_t orig = fRegSaveOk ? fAwSave[b * 4 + n] :
                                    regRead(MT_AGG_AWSCR0(b, n));
                    if (orig == 0)
                        continue;
                    regWrite(MT_AGG_AWSCR0(b, n),
                             (orig & 0xffff0000U) | lo);
                }
            }
            snprintf(rg, sizeof(rg),
                     "awscr lo=%04x rb b1=%08x/%08x/%08x/%08x",
                     (unsigned)lo,
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 3)));
            hwProp("MtkRegWr", rg);
        } else if (rq >= 21 && rq <= 24) {
            /* Single-AC AWSCR low16 probes (high16 kept, saved by MTWRs,
             * restored by MTWRr):
             *   MTWRe(21): AC1 lo=0x0100   MTWRg(22): AC3 lo=0x0100
             *   MTWRh(23): AC1 lo=0x4400   MTWRi(24): AC3 lo=0x3f40
             * (the h/i variants raise the field by +0x2000 vs defaults
             * 0x2400/0x1f40 to see whether the field scales TX_DELAY). */
            uint32_t ac = (rq == 21 || rq == 23) ? 1U : 3U;
            uint32_t lo = (rq == 21 || rq == 22) ? 0x0100U :
                          ((rq == 23) ? 0x4400U : 0x3f40U);
            uint32_t b;
            for (b = 0; b < 2; b++) {
                uint32_t orig = fRegSaveOk ? fAwSave[b * 4 + ac] :
                                regRead(MT_AGG_AWSCR0(b, ac));
                if (orig == 0)
                    continue;
                regWrite(MT_AGG_AWSCR0(b, ac),
                         (orig & 0xffff0000U) | lo);
            }
            snprintf(rg, sizeof(rg),
                     "awscr ac=%u lo=%04x rb b1=%08x/%08x/%08x/%08x",
                     (unsigned)ac, (unsigned)lo,
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 3)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 25 || rq == 26) {
            /* MTWRx/y: explicit low16 write to AWSCR AC1 (25) or AC3 (26),
             * high16 preserved from saved originals. */
            uint32_t ac = (rq == 25) ? 1U : 3U;
            uint32_t lo = fAwProbeVal & 0xffffU;
            uint32_t b;
            for (b = 0; b < 2; b++) {
                uint32_t orig = fRegSaveOk ? fAwSave[b * 4 + ac] :
                                regRead(MT_AGG_AWSCR0(b, ac));
                if (orig == 0)
                    continue;
                regWrite(MT_AGG_AWSCR0(b, ac),
                         (orig & 0xffff0000U) | lo);
            }
            snprintf(rg, sizeof(rg),
                     "awscr ac=%u lo=%04x rb b1=%08x/%08x/%08x/%08x",
                     (unsigned)ac, (unsigned)lo,
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 3)));
            hwProp("MtkRegWr", rg);
        } else if (rq == 27 || rq == 28) {
            /* MTWRz/v: full 32-bit AWSCR write to AC1 (27) or AC3 (28). */
            uint32_t ac = (rq == 27) ? 1U : 3U;
            uint32_t v = fAwProbeVal;
            uint32_t b;
            for (b = 0; b < 2; b++) {
                uint32_t orig = fRegSaveOk ? fAwSave[b * 4 + ac] :
                                regRead(MT_AGG_AWSCR0(b, ac));
                if (orig == 0)
                    continue;
                regWrite(MT_AGG_AWSCR0(b, ac), v);
            }
            snprintf(rg, sizeof(rg),
                     "awscr ac=%u full=%08x rb b1=%08x/%08x/%08x/%08x",
                     (unsigned)ac, (unsigned)v,
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 0)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 1)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 2)),
                     (unsigned)regRead(MT_AGG_AWSCR0(1, 3)));
            hwProp("MtkRegWr", rg);
        } else if (rq >= 29 && rq <= 32) {
            /* MTDM: WFDMA DMASHDL enable/bypass experiment.  Linux clears
             * EXT0 TX_DMASHDL_ENABLE + sets SW_CONTROL BYPASS in
             * dma_disable; our WFSYS reset after that may have wiped them
             * (current EXT0 bit6=1, SW_CONTROL=0).  rq29=apply both,
             * rq30=restore saved, rq31=clear EXT0 bit6 only,
             * rq32=set BYPASS only.  Auto-reverts after 15s. */
            uint32_t e0, sw;
            if (rq == 30) {
                if (fDmasdState) {
                    regWrite(MT_WFDMA0_GLO_CFG_EXT0, fDmasdSaveExt0);
                    regWrite(MT_DMASHDL_SW_CONTROL, fDmasdSaveSw);
                    fDmasdState = 0;
                    fDmasdTick = 0;
                }
                e0 = regRead(MT_WFDMA0_GLO_CFG_EXT0);
                sw = regRead(MT_DMASHDL_SW_CONTROL);
                snprintf(rg, sizeof(rg),
                         "dmashdl restore saved ext0=%08x sw=%08x now ext0=%08x sw=%08x",
                         (unsigned)fDmasdSaveExt0, (unsigned)fDmasdSaveSw,
                         (unsigned)e0, (unsigned)sw);
            } else {
                if (!fDmasdState) {
                    fDmasdSaveExt0 = regRead(MT_WFDMA0_GLO_CFG_EXT0);
                    fDmasdSaveSw = regRead(MT_DMASHDL_SW_CONTROL);
                }
                if (rq == 29 || rq == 31)
                    regRmw(MT_WFDMA0_GLO_CFG_EXT0, 0,
                           MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
                if (rq == 29 || rq == 32)
                    regRmw(MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS,
                           MT_DMASHDL_DMASHDL_BYPASS);
                fDmasdTick = mach_absolute_time();
                fDmasdState = 1;
                e0 = regRead(MT_WFDMA0_GLO_CFG_EXT0);
                sw = regRead(MT_DMASHDL_SW_CONTROL);
                snprintf(rg, sizeof(rg),
                         "dmashdl apply rq=%d was ext0=%08x sw=%08x now ext0=%08x sw=%08x",
                         rq, (unsigned)fDmasdSaveExt0, (unsigned)fDmasdSaveSw,
                         (unsigned)e0, (unsigned)sw);
            }
            hwProp("MtkDmasd", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq >= 33 && rq <= 36) {
            /* MTAM<c>: vendor ARB_AC_MODE experiment (0x820e315c). */
            uint32_t now1 = regRead(MT_ARB_AC_MODE(1));
            uint32_t now0 = regRead(MT_ARB_AC_MODE(0));
            if (rq == 36 && fArbAcState) {
                regWrite(MT_ARB_AC_MODE(0), fArbAcSave[0]);
                regWrite(MT_ARB_AC_MODE(1), fArbAcSave[1]);
                fArbAcState = 0;
                fArbAcTick = 0;
                now1 = regRead(MT_ARB_AC_MODE(1));
                now0 = regRead(MT_ARB_AC_MODE(0));
                snprintf(rg, sizeof(rg),
                         "arbacmode restore saved b1=%08x b0=%08x now b1=%08x b0=%08x",
                         (unsigned)fArbAcSave[1], (unsigned)fArbAcSave[0],
                         (unsigned)now1, (unsigned)now0);
            } else if (rq == 34 || rq == 35) {
                if (!fArbAcState) {
                    fArbAcSave[0] = now0;
                    fArbAcSave[1] = now1;
                }
                fArbAcLast = (rq == 34) ? 0U : 0xffffU;
                regWrite(MT_ARB_AC_MODE(0), fArbAcLast);
                regWrite(MT_ARB_AC_MODE(1), fArbAcLast);
                fArbAcTick = mach_absolute_time();
                fArbAcState = 1;
                now1 = regRead(MT_ARB_AC_MODE(1));
                now0 = regRead(MT_ARB_AC_MODE(0));
                snprintf(rg, sizeof(rg),
                         "arbacmode apply rq=%d val=%08x saved b1=%08x b0=%08x now b1=%08x b0=%08x",
                         rq, (unsigned)fArbAcLast, (unsigned)fArbAcSave[1],
                         (unsigned)fArbAcSave[0], (unsigned)now1, (unsigned)now0);
            } else {
                snprintf(rg, sizeof(rg),
                         "arbacmode read b1=%08x b0=%08x saved b1=%08x b0=%08x state=%d",
                         (unsigned)now1, (unsigned)now0,
                         (unsigned)fArbAcSave[1], (unsigned)fArbAcSave[0],
                         fArbAcState);
            }
            hwProp("MtkArbAcMode", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq >= 37 && rq <= 40) {
            /* MTGC<c>: WFDMA0_GLO_CFG.CSR_DISP_BASE_PTR_CHAIN_EN experiment.
             * rq37=read, rq38=clear bit15 (vendor manual prefetch mode),
             * rq39=set bit15 (Linux mode), rq40=restore saved. */
            uint32_t cfg = regRead(MT_WFDMA0_GLO_CFG);
            if (rq == 40 && fGloState) {
                regWrite(MT_WFDMA0_GLO_CFG, fGloSave);
                fGloState = 0;
                fGloTick = 0;
            } else if (rq == 38 || rq == 39) {
                uint32_t nv;
                if (!fGloState)
                    fGloSave = cfg;
                nv = fGloSave;
                if (rq == 38)
                    nv &= ~MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN;
                else
                    nv |= MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN;
                regWrite(MT_WFDMA0_GLO_CFG, nv);
                /* vendor mt7961Connac2xWfdmaManualPrefetch prefetch table */
                regWrite(MT_WFDMA0_RX_RING0_EXT_CTRL, 0x00000004U);
                regWrite(MT_WFDMA0_RX_RING2_EXT_CTRL, 0x00400004U);
                regWrite(MT_WFDMA0_RX_RING3_EXT_CTRL, 0x00800004U);
                regWrite(MT_WFDMA0_RX_RING4_EXT_CTRL, 0x00c00004U);
                regWrite(MT_WFDMA0_RX_RING5_EXT_CTRL, 0x01000004U);
                regWrite(MT_WFDMA0_TX_RING0_EXT_CTRL, 0x01400004U);
                regWrite(MT_WFDMA0_TX_RING1_EXT_CTRL, 0x01800004U);
                regWrite(MT_WFDMA0_TX_RING2_EXT_CTRL, 0x01c00004U);
                regWrite(MT_WFDMA0_TX_RING3_EXT_CTRL, 0x02000004U);
                regWrite(MT_WFDMA0_TX_RING4_EXT_CTRL, 0x02400004U);
                regWrite(MT_WFDMA0_TX_RING5_EXT_CTRL, 0x02800004U);
                regWrite(MT_WFDMA0_TX_RING6_EXT_CTRL, 0x02c00004U);
                regWrite(MT_WFDMA0_TX_RING16_EXT_CTRL, 0x03400004U);
                regWrite(MT_WFDMA0_TX_RING17_EXT_CTRL, 0x03800004U);
                fGloTick = mach_absolute_time();
                fGloState = 1;
            }
            snprintf(rg, sizeof(rg),
                     "glocfg rq=%d saved=%08x now=%08x tx0ext=%08x state=%d",
                     rq, (unsigned)fGloSave,
                     (unsigned)regRead(MT_WFDMA0_GLO_CFG),
                     (unsigned)regRead(MT_WFDMA0_TX_RING0_EXT_CTRL),
                     fGloState);
            hwProp("MtkGloCfg", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq == 41) {
            /* MTRD<8hex>: read one register inside a known-safe mapped block. */
            uint32_t a = fRegAddr, val = 0;
            int safe = ((a & 3U) == 0) &&
                (((a >= 0x820c0000U && a <= 0x820cffffU)) ||
                 ((a >= 0x820e0000U && a <= 0x820fafffU)) ||
                 ((a >= 0x000d4000U && a <= 0x000d7fffU)) ||
                 ((a >= 0x7c020000U && a <= 0x7c027fffU)));
            if (safe)
                val = regRead(a);
            snprintf(rg, sizeof(rg), "read addr=%08x val=%08x ok=%d",
                     (unsigned)a, (unsigned)val, safe);
            hwProp("MtkRegRead", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq == 42) {
            /* MTRB<8hex><2hex>: read up to 32 registers into MtkRegBlock. */
            uint32_t a = fRegAddr, n = fRegCount, i;
            char blk[560];
            int dl = 0;
            int ok = 1;
            if (n < 1 || n > 32 || (a & 3U) != 0)
                ok = 0;
            if (ok) {
                for (i = 0; i < n; i++) {
                    uint32_t x = a + i * 4U;
                    if (!(((x >= 0x820c0000U && x <= 0x820cffffU)) ||
                          ((x >= 0x820e0000U && x <= 0x820fafffU)) ||
                          ((x >= 0x000d4000U && x <= 0x000d7fffU)) ||
                          ((x >= 0x7c020000U && x <= 0x7c027fffU)))) {
                        ok = 0;
                        break;
                    }
                }
            }
            dl = snprintf(blk, sizeof(blk), "base=%08x n=%u ok=%d", (unsigned)a,
                          (unsigned)n, ok);
            if (ok) {
                for (i = 0; i < n && dl < (int)sizeof(blk) - 16; i++) {
                    dl += snprintf(blk + dl, sizeof(blk) - (size_t)dl, " %08x",
                                   (unsigned)regRead(a + i * 4U));
                }
            }
            snprintf(rg, sizeof(rg), "%s", blk);
            hwProp("MtkRegBlock", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq == 43) {
            /* MTRW<8hex><8hex>: safe experimental MAC register write.
             * Allowed only in BN0 LMAC CFG/TRB/AGG/ARB/TMAC (0x820e0000-
             * 0x820e4fff), 4-byte aligned; auto-revert after 8s. */
            uint32_t a = fRegAddr, v = fRegWrVal;
            int safe = ((a & 3U) == 0) &&
                       (((a >= 0x820e0000U) && (a <= 0x820e4fffU)) ||
                        ((a >= 0x820cd000U) && (a <= 0x820cd007U)));
            int slot = -1, act = 0, ri;
            uint32_t saved = 0;
            if (safe) {
                for (ri = 0; ri < 4; ri++)
                    if (fRegWrState[ri] && fRegWrAddr[ri] == a) { slot = ri; break; }
                if (slot < 0) {
                    for (ri = 0; ri < 4; ri++)
                        if (!fRegWrState[ri]) { slot = ri; break; }
                    if (slot < 0) {
                        /* recycle oldest active slot */
                        slot = 0;
                        for (ri = 1; ri < 4; ri++)
                            if (fRegWrTick[ri] < fRegWrTick[slot]) slot = ri;
                        regWrite(fRegWrAddr[slot], fRegWrSave[slot]);
                        fRegWrState[slot] = 0;
                    }
                    fRegWrAddr[slot] = a;
                    fRegWrSave[slot] = regRead(a);
                    fRegWrState[slot] = 1;
                }
                regWrite(a, v);
                fRegWrTick[slot] = mach_absolute_time();
                saved = fRegWrSave[slot];
            }
            for (ri = 0; ri < 4; ri++) act += fRegWrState[ri] ? 1 : 0;
            snprintf(rg, sizeof(rg),
                     "write addr=%08x val=%08x saved=%08x now=%08x safe=%d state=%d slot=%d n=%d",
                     (unsigned)a, (unsigned)v, (unsigned)saved,
                     safe ? (unsigned)regRead(a) : 0U, safe,
                     slot >= 0 ? fRegWrState[slot] : 0, slot, act);
            hwProp("MtkRegWrite", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        } else if (rq == 44) {
            {
                int ri, n = 0;
                uint32_t la = 0, ls = 0, ln = 0;
                for (ri = 0; ri < 4; ri++) {
                    if (fRegWrState[ri]) {
                        regWrite(fRegWrAddr[ri], fRegWrSave[ri]);
                        fRegWrState[ri] = 0;
                        fRegWrTick[ri] = 0;
                        la = fRegWrAddr[ri];
                        ls = fRegWrSave[ri];
                        ln = regRead(fRegWrAddr[ri]);
                        n++;
                    }
                }
                snprintf(rg, sizeof(rg),
                         "restore addr=%08x saved=%08x now=%08x state=0 restored=%d",
                         (unsigned)la, (unsigned)ls, (unsigned)ln, n);
            }
            hwProp("MtkRegWrite", rg);
            XYLog("%s: %s\n", __FUNCTION__, rg);
        }
    }
    if (fPmReq >= 0) {
        int rq = fPmReq;
        int rds = -99, rps = -99;
        char pg[96];
        fPmReq = -1;
        if (rq == 0 || rq == 4)
            rds = mcuSetDeepSleep(0);
        if (rq == 1)
            rds = mcuSetDeepSleep(1);
        if (rq == 2)
            rps = mcuSetPsProfile(2);
        if (rq == 3 || rq == 4)
            rps = mcuSetPsProfile(0);
        snprintf(pg, sizeof(pg), "req=%d ds=%d ps=%d bssps=0x%x",
                 rq, rds, rps, (unsigned)fBssPsStatus);
        hwProp("MtkPm", pg);
        XYLog("%s: %s\n", __FUNCTION__, pg);
    }
    if (fHwCrypto && fHwCryptoRevertTick != 0 &&
        mach_absolute_time() >= fHwCryptoRevertTick) {
        fHwCrypto = false;
        fHwCryptoRevertTick = 0;
        fWtblHdrTrans = false;
        fHwDbg = false;
        regRmw(MT_MDP_DCR0, 0, MT_MDP_DCR0_DAMSDU_EN |
               MT_MDP_DCR0_RX_HDR_TRANS_EN);
        fKeyPairValid = false;
        fKeyGroupValid = false;
        fAuthTestDone = false;
        fAuthTestTries = 0;
        fAuthRetryTick = 0;
        fReconnecting = true;
        hwProp("MtkHwCrypto", "auto-revert timeout state=off");
        if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
            !fInNewState && !fPendingNsValid) {
            ieee80211_new_state(fIc, IEEE80211_S_AUTH,
                                IEEE80211_FC0_SUBTYPE_DEAUTH);
        }
    }
    if (fHwCryptoReq >= 0) {
        int rq = fHwCryptoReq;
        char hc[160];
        fHwCryptoReq = -1;
        if (rq != 2) {
            fHwDbg = (rq != 0);
            if (fHwDbg) {
                fRxProtDbgN = 0;
                fRxProtDbgOff = fRxProtDbgLen = 0;
                fRxProtDbgRawN = fRxProtDbgFrN = 0;
                fRxAnyDbgN = 0;
                fRxAnyDbgOff = fRxAnyDbgLen = 0;
                fSnTrIdx = 0;
            }
        }
        if (rq == 2) {
            snprintf(hc, sizeof(hc), "state=%s dcr0=%08x htr=%d revert_ms=%llu",
                     fHwCrypto ? "on" : "off",
                     (unsigned)regRead(MT_MDP_DCR0), fWtblHdrTrans ? 1 : 0,
                     fHwCryptoRevertTick != 0 ?
                     (unsigned long long)((fHwCryptoRevertTick >
                         mach_absolute_time() ? fHwCryptoRevertTick - mach_absolute_time() : 0) / 1000000ULL) : 0ULL);
        } else {
            bool want = (rq != 0);
            if (want != fHwCrypto) {
                if (want) {
                    fHwCryptoOrig = fHwCrypto;
                    fHwCrypto = true;
                    fHwCryptoRevertTick = mach_absolute_time() + 60000000000ULL;
                    fRxProtDbgN = 0;
                    fRxProtDbgOff = fRxProtDbgLen = 0;
                    fRxProtDbgRawN = fRxProtDbgFrN = 0;
                    fRxAnyDbgN = 0;
                    fRxAnyDbgOff = fRxAnyDbgLen = 0;
                    fWtblHdrTrans = (rq == 4);
                    if (rq == 1 || rq == 4) {
                        /* MTHW1/MTHW3: Linux mac_init enables MDP DAMSDU + RX
                         * header translation offloads; our default disables
                         * them for software CCMP. */
                        regRmw(MT_MDP_DCR0, MT_MDP_DCR0_DAMSDU_EN |
                               MT_MDP_DCR0_RX_HDR_TRANS_EN,
                               MT_MDP_DCR0_DAMSDU_EN |
                               MT_MDP_DCR0_RX_HDR_TRANS_EN);
                    } else {
                        /* MTHW2: keep default DCR0 (no hw offload bits). */
                        regRmw(MT_MDP_DCR0, 0, MT_MDP_DCR0_DAMSDU_EN |
                               MT_MDP_DCR0_RX_HDR_TRANS_EN);
                    }
                } else {
                    fHwCrypto = false;
                    fHwCryptoRevertTick = 0;
                    fWtblHdrTrans = false;
                    regRmw(MT_MDP_DCR0, 0, MT_MDP_DCR0_DAMSDU_EN |
                           MT_MDP_DCR0_RX_HDR_TRANS_EN);
                }
                fKeyPairValid = false;
                fKeyGroupValid = false;
                fAuthTestDone = false;
                fAuthTestTries = 0;
                fAuthRetryTick = 0;
                fReconnecting = true;
                if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
                    !fInNewState && !fPendingNsValid) {
                    ieee80211_new_state(fIc, IEEE80211_S_AUTH,
                                        IEEE80211_FC0_SUBTYPE_DEAUTH);
                }
            }
            snprintf(hc, sizeof(hc), "set req=%d state=%s dcr0=%08x htr=%d",
                     rq, fHwCrypto ? "on" : "off",
                     (unsigned)regRead(MT_MDP_DCR0), fWtblHdrTrans ? 1 : 0);
        }
        hwProp("MtkHwCrypto", hc);
        XYLog("%s: %s\n", __FUNCTION__, hc);
    }
    if (fBssidPinReqFlag) {
        bool was = false, had = false;
        int bi;
        char bp[96];
        fBssidPinReqFlag = 0;
        for (bi = 0; bi < 6; bi++) {
            if (fBssidPin[bi] != 0) had = true;
            if (fBssidPinReq[bi] != 0) was = true;
        }
        memcpy(fBssidPin, fBssidPinReq, sizeof(fBssidPin));
        /* Feed the pin into net80211's DESBSSID filter so scan-based BSS
         * selection (ieee80211_node_choose_bss -> ieee80211_match_bss)
         * rejects every non-pinned AP.  mwxAuthTest's score bonus alone is
         * not enough because normal reconnects select via scanning. */
        if (fIc != NULL) {
            if (was) {
                memcpy(fIc->ic_des_bssid, fBssidPin, 6);
                fIc->ic_flags |= IEEE80211_F_DESBSSID;
            } else if (had) {
                memset(fIc->ic_des_bssid, 0, 6);
                fIc->ic_flags &= ~IEEE80211_F_DESBSSID;
            }
        }
        fBssidPinFixes = 0;
        snprintf(bp, sizeof(bp), "pin=%02x:%02x:%02x:%02x:%02x:%02x%s fixes=0",
                 fBssidPin[0], fBssidPin[1], fBssidPin[2],
                 fBssidPin[3], fBssidPin[4], fBssidPin[5],
                 was ? "" : " (cleared)");
        hwProp("MtkBssPin", bp);
        XYLog("%s: %s\n", __FUNCTION__, bp);
#ifdef AIRPORT_WCL
        /* Under WCL, joins are driven by airportd's setWCL_ASSOCIATE path;
         * startWCLJoin() overrides the requested BSSID with fBssidPin.
         * Triggering a raw net80211 rescan here would bypass WCL's
         * joinBSSID bookkeeping and leave 4-way/first-beacon checks stuck. */
#else
        if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
            !fInNewState && !fPendingNsValid) {
            fReconnecting = true;
            fAuthTestDone = false;
            fAuthTestTries = 0;
            fAuthRetryTick = 0;
            if (fBssidPinBgReq) {
                /* Exercise net80211 roaming: background scan + end_scan
                 * compares the pinned BSS against curbs and switches via
                 * ieee80211_node_switch_bss() when different. */
                fIc->ic_flags &= ~IEEE80211_F_DISABLE_BG_AUTO_CONNECT;
                ieee80211_begin_bgscan(&fIc->ic_if);
                fRoamReqCount++;
                snprintf(bp, sizeof(bp),
                         "pin=%02x:%02x:%02x:%02x:%02x:%02x%s mode=bgscan bg=%d started=%d",
                         fBssidPin[0], fBssidPin[1], fBssidPin[2],
                         fBssidPin[3], fBssidPin[4], fBssidPin[5],
                         was ? "" : " (cleared)",
                         (fIc->ic_flags & IEEE80211_F_BGSCAN) ? 1 : 0,
                         ((fIc->ic_flags & IEEE80211_F_BGSCAN) ||
                          fBgScanReq != 0) ? 1 : 0);
                hwProp("MtkBssPin", bp);
                XYLog("%s: %s\n", __FUNCTION__, bp);
            } else {
                /* Full rescan so ieee80211_end_scan applies the DESBSSID pin
                 * and starts AUTH to the pinned BSS. */
                ieee80211_new_state(fIc, IEEE80211_S_SCAN, -1);
            }
        }
#endif
        fBssidPinBgReq = 0;
    }
    if (fIc != NULL &&
        (fBssidPin[0] | fBssidPin[1] | fBssidPin[2] |
         fBssidPin[3] | fBssidPin[4] | fBssidPin[5]) != 0) {
        /* Keep the DESBSSID filter latched while a pin is active: IO80211
         * calls setASSOCIATE() -> associateSSID() around link-down/SCAN,
         * which clears DESBSSID when Apple's ad_bssid is zero.  Re-assert
         * every poll tick so ieee80211_end_scan can only pick the pin. */
        bool pinfix = false;
        if (memcmp(fIc->ic_des_bssid, fBssidPin, 6) != 0) {
            memcpy(fIc->ic_des_bssid, fBssidPin, 6);
            pinfix = true;
        }
        if (!(fIc->ic_flags & IEEE80211_F_DESBSSID)) {
            fIc->ic_flags |= IEEE80211_F_DESBSSID;
            pinfix = true;
        }
        if (pinfix) {
            char pb[96];
            fBssidPinFixes++;
            snprintf(pb, sizeof(pb),
                     "pin=%02x:%02x:%02x:%02x:%02x:%02x fixes=%u",
                     fBssidPin[0], fBssidPin[1], fBssidPin[2],
                     fBssidPin[3], fBssidPin[4], fBssidPin[5],
                     (unsigned)fBssidPinFixes);
            hwProp("MtkBssPin", pb);
            XYLog("%s: %s\n", __FUNCTION__, pb);
        }
    }
    if (fRoamReq) {
        char rg[128];
        bool started = false;
        fRoamReq = 0;
        fRoamReqCount++;
        if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
            fIc->ic_bss != NULL && !fInNewState && !fPendingNsValid) {
            /* Allow auto-connect on this roaming scan even if a recent
             * location/cache bgscan set DISABLE_BG_AUTO_CONNECT. */
            fIc->ic_flags &= ~IEEE80211_F_DISABLE_BG_AUTO_CONNECT;
            ieee80211_begin_bgscan(&fIc->ic_if);
            started = (fIc->ic_flags & IEEE80211_F_BGSCAN) != 0 ||
                      fBgScanReq != 0;
        }
        snprintf(rg, sizeof(rg),
                 "force n=%u started=%d state=%s bg=%d dis=%d bgfails=%u runs=%u",
                 (unsigned)fRoamReqCount, started ? 1 : 0,
                 fIc != NULL ? ieee80211_state_name[fIc->ic_state] : "?",
                 (fIc != NULL && (fIc->ic_flags & IEEE80211_F_BGSCAN)) ? 1 : 0,
                 (fIc != NULL &&
                  (fIc->ic_flags & IEEE80211_F_DISABLE_BG_AUTO_CONNECT)) ? 1 : 0,
                 (unsigned)(fIc != NULL ? fIc->ic_bgscan_fail : 0),
                 (unsigned)fBgScanRuns);
        hwProp("MtkRoam", rg);
        XYLog("%s: %s\n", __FUNCTION__, rg);
    }
    if (fEdcaReqProfile >= 0) {
        fEdcaProfile = fEdcaReqProfile;
        fEdcaReqProfile = -1;
        (void)mcuSetEdca(fIc);
    }
    if (fTmacReq >= 0) {
        int rq = fTmacReq;
        fTmacReq = -1;
        char tg[128];
        if (rq == 100) {
            for (uint32_t b = 0; b < 2; b++)
                regWrite(MT_TMAC_CTCR0(b), 0);
            snprintf(tg, sizeof(tg), "ctcr0=0 rb0=%08x rb1=%08x",
                     (unsigned)regRead(MT_TMAC_CTCR0(0)),
                     (unsigned)regRead(MT_TMAC_CTCR0(1)));
            hwProp("MtkMacTiming", tg);
            XYLog("%s: %s\n", __FUNCTION__, tg);
        } else if (rq == 101) {
            for (uint32_t b = 0; b < 2; b++) {
                regWrite(MT_TMAC_CTCR0(b), 0x3fU);
                regRmw(MT_TMAC_CTCR0(b),
                       MT_TMAC_CTCR0_INS_DDLMT_EN |
                       MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN,
                       MT_TMAC_CTCR0_INS_DDLMT_EN |
                       MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN);
            }
            snprintf(tg, sizeof(tg), "ctcr0=rst rb0=%08x rb1=%08x",
                     (unsigned)regRead(MT_TMAC_CTCR0(0)),
                     (unsigned)regRead(MT_TMAC_CTCR0(1)));
            hwProp("MtkMacTiming", tg);
            XYLog("%s: %s\n", __FUNCTION__, tg);
        } else if (rq == 120 || rq == 121) {
            /* Slot override re-association request (MTIF marker). */
            char ig[64];
            if (rq == 121)
                fBssSlotOverride = -1;
            snprintf(ig, sizeof(ig), "slot=%d reassoc=%d",
                     (int)fBssSlotOverride,
                     (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN) ? 1 : 0);
            hwProp("MtkIfsSlot", ig);
            if (fIc != NULL && fIc->ic_state == IEEE80211_S_RUN &&
                !fInNewState && !fPendingNsValid) {
                fReconnecting = true;
                ieee80211_new_state(fIc, IEEE80211_S_AUTH,
                                    IEEE80211_FC0_SUBTYPE_DEAUTH);
            }
        } else {
            macSetSlot((uint32_t)rq);
        }
    }
    if (fRxBudgetChg) {
        char bg[64];
        fRxBudgetChg = 0;
        snprintf(bg, sizeof(bg), "budget=%d pollmax=%d", fRxBudget, fRxPollMax);
        hwProp("MtkRxBudget", bg);
    }
    if (gRxAccumChg) {
        char ag[96];
        gRxAccumChg = 0;
        snprintf(ag, sizeof(ag), "target=%d tmo=%u flushes=%u maxbatch=%u hold=%u",
                 gRxAccumTarget, (unsigned)gRxAccumTimeoutUs,
                 (unsigned)gRxAccumFlushes, (unsigned)gRxAccumMaxBatch,
                 (unsigned)gRxHold.ml_len);
        hwProp("MtkRxAccum", ag);
    }
    {
        uint64_t rnow = mach_absolute_time();
        if (fLastReportTick == 0 ||
            rnow - fLastReportTick >= 1000000000ULL) {
            fLastReportTick = rnow;
            reportRxTxProps();
        }
    }
    return work;
}

int MtkMwx::
mwxAuthTest(struct ieee80211com *ic)
{
    struct ieee80211_node *selbs = NULL, *selOpen = NULL, *ni;
    char res[280], ssid[33];
    uint8_t bssid[6], state0;
    uint8_t ch = 0;
    int rv, t, j, sl, rssi = -128, is_open = 0;

    if (ic == NULL)
        return EINVAL;
    if (fHwType == MWX_HW_MT7925 && fMt7925BringupOnly) {
        hwProp("MtkAuthTest", "skipped-mt7925-bringup");
        return EIO;
    }
    if (fMcuCoredump > 0) {
        hwProp("MtkAuthTest", "unavailable:fw-coredump");
        return EIO;
    }
    if (ic->ic_des_esslen == 0 || ic->ic_des_esslen > IEEE80211_NWID_LEN) {
        hwProp("MtkAuthTest", "unavailable:no-ssid");
        return EINVAL;
    }
    fAuthTestTries++;
    fRxAuthResp = 0;
    fRxAssocResp = 0;
    fRxAction = 0;
    fRxAmsdu = 0;
    fRxAmpdu = 0;
    fActCount = 0;
    fActLen = 0;
    memset(fActBuf, 0, sizeof(fActBuf));
    fBaStarts = fBaStops = 0;
    fBaLastTid = fBaLastSsn = fBaLastWin = 0;
    fBaLastRv = 0;
    fBaLastSt = 0;
    fBaRespN = fBaRespStatus = fBaRespTid = fBaRespBufsz = 0;
    fBaRespPolicy = fBaRespAmsdu = fBaRespTimeout = 0;
    fRxData = 0;
    fRxDataLen = 0;
    fRxDataFc = 0;
    fRxDataInjected = 0;
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        if (ni->ni_esslen == 0 || ni->ni_chan == NULL || ni->ni_chan->ic_freq == 0)
            continue;
        if (ic->ic_des_esslen > 0 &&
            (ni->ni_esslen != ic->ic_des_esslen ||
             memcmp(ni->ni_essid, ic->ic_des_essid, ni->ni_esslen) != 0))
            continue;
        {
            /* P5 wake: strongly prefer the 5 GHz radios of the AP (and
             * especially UNII-3 ch>=149 VHT80) over 2.4 GHz so re-association
             * after wake stays on the fast 5 GHz BSS instead of a stronger
             * 2.4 GHz HT20 BSS (e.g. ch3 rssi -33 vs ch149 rssi -44 + 8 dB).
             * P6a: if a BSS advertises VHT 160 MHz (VHT Operation width=2 and
             * peer VHT caps support 160MHz) give it the highest weight so a
             * 160 MHz-capable router is actually exercised instead of always
             * landing on the 80 MHz ch149 BSS (no effect while the AP only
             * advertises 80 MHz). */
            int is5 = IEEE80211_IS_CHAN_5GHZ(ni->ni_chan);
            int hi = is5 && ieee80211_chan2ieee(ic, ni->ni_chan) >= 149;
            int w160 = fHwType == MWX_HW_MT7922 &&
                       (ni->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_160MHZ) &&
                       (ni->ni_vhtcaps & IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK);
            int pin_bonus = (fBssidPin[0] | fBssidPin[1] | fBssidPin[2] |
                             fBssidPin[3] | fBssidPin[4] | fBssidPin[5]) &&
                            memcmp(ni->ni_bssid, fBssidPin, 6) == 0 ? 1000 : 0;
            int sbonus = (hi ? 24 : (is5 ? 14 : 0)) + (w160 ? 40 : 0) + pin_bonus;
            if ((ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY) == 0) {
                int o5 = selOpen && IEEE80211_IS_CHAN_5GHZ(selOpen->ni_chan);
                int oben = o5 && ieee80211_chan2ieee(ic, selOpen->ni_chan) >= 149;
                int ow160 = selOpen && fHwType == MWX_HW_MT7922 &&
                            (selOpen->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_160MHZ) &&
                            (selOpen->ni_vhtcaps & IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK);
                int opin_bonus = selOpen &&
                    (fBssidPin[0] | fBssidPin[1] | fBssidPin[2] |
                     fBssidPin[3] | fBssidPin[4] | fBssidPin[5]) &&
                    memcmp(selOpen->ni_bssid, fBssidPin, 6) == 0 ? 1000 : 0;
                int obonus = (oben ? 24 : (o5 ? 14 : 0)) + (ow160 ? 40 : 0) + opin_bonus;
                if (selOpen == NULL ||
                    (int)ni->ni_rssi + sbonus > (int)selOpen->ni_rssi + obonus)
                    selOpen = ni;
            }
            {
                int b5 = selbs && IEEE80211_IS_CHAN_5GHZ(selbs->ni_chan);
                int bbon = b5 && ieee80211_chan2ieee(ic, selbs->ni_chan) >= 149;
                int bw160 = selbs && fHwType == MWX_HW_MT7922 &&
                            (selbs->ni_vht_chanwidth == IEEE80211_VHT_CHANWIDTH_160MHZ) &&
                            (selbs->ni_vhtcaps & IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK);
                int bpin_bonus = selbs &&
                    (fBssidPin[0] | fBssidPin[1] | fBssidPin[2] |
                     fBssidPin[3] | fBssidPin[4] | fBssidPin[5]) &&
                    memcmp(selbs->ni_bssid, fBssidPin, 6) == 0 ? 1000 : 0;
                int bbonus = (bbon ? 24 : (b5 ? 14 : 0)) + (bw160 ? 40 : 0) + bpin_bonus;
                if (selbs == NULL ||
                    (int)ni->ni_rssi + sbonus > (int)selbs->ni_rssi + bbonus)
                    selbs = ni;
            }
        }
    }
    if (selbs == NULL) {
        hwProp("MtkAuthTest", "no-nodes");
        return ENOENT;
    }
    if (selOpen != NULL) {
        selbs = selOpen;
        is_open = 1;
    }
    sl = selbs->ni_esslen > 32 ? 32 : selbs->ni_esslen;
    for (j = 0; j < sl; j++) {
        uint8_t c = selbs->ni_essid[j];
        ssid[j] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
    }
    ssid[sl] = '\0';
    memcpy(bssid, selbs->ni_bssid, 6);
    ch = (uint8_t)ieee80211_chan2ieee(ic, selbs->ni_chan);
    rssi = (int)selbs->ni_rssi + MTK_MIN_DBM;
    state0 = (uint8_t)ic->ic_state;

    fInjectRx = true;
    ieee80211_node_join_bss(ic, selbs, 0);
    rv = (ic->ic_state >= IEEE80211_S_AUTH) ? 0 : EIO;
    if (rv == 0) {
        for (t = 0; t < 150; t++) {
            mcuPollRx();
            rxPollDataRing();
            if (ic->ic_state == IEEE80211_S_RUN)
                break;
            if (fRxAuthResp > 0 && fRxAssocResp > 0)
                break;
            IOSleep(20);
        }
    }
    if (ic->ic_state == IEEE80211_S_RUN)
        (void)mwxDataTest(ic);
    snprintf(res, sizeof(res),
             "%s open=%d ssid=%s bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%u rssi=%d state=%s>%s tx=%u/%u rx_auth=%u rx_assoc=%u chset=%s staset=%s",
             (rv == 0 && ic->ic_state == IEEE80211_S_RUN) ? "ok" :
             (rv == 0 ? "partial" : "unavailable"),
             is_open, ssid, bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
             (unsigned)ch, rssi, ieee80211_state_name[state0],
             ieee80211_state_name[ic->ic_state],
             (unsigned)fTxOk, (unsigned)fTxFrames,
             (unsigned)fRxAuthResp, (unsigned)fRxAssocResp,
             fCurChan == (uint32_t)ch ? "ok" : "no",
             fStaAdded ? "ok" : "no");
    if (ic->ic_state == IEEE80211_S_RUN) {
        fAuthTestDone = true;
        fReconnecting = false;
    } else if (fAuthTestTries >= 3)
        fAuthTestDone = true;
    else
        fAuthRetryTick = mach_absolute_time() + 3000000000ULL;
    hwProp("MtkAuthTest", res);
    hwProp("MtkStaState", ieee80211_state_name[ic->ic_state]);
    fLastStaState = (uint32_t)ic->ic_state;
    reportRxTxProps();
    XYLog("%s: %s\n", __FUNCTION__, res);
    return rv;
}

/*
 * P3 scan: OpenBSD mt7921_mcu_hw_scan / mt7921_mcu_hw_scan_cancel.
 * Request payload is struct mt76_connac_hw_scan_req (connac2, 1186 bytes):
 * active scan over ic_channels[] (band 1 = 2.4GHz, band 2 = 5GHz,
 * channel_num = ieee80211_mhz2ieee(ic_freq)), dwell 120, split scan,
 * wildcard BSSID. Sent via CE START_HW_SCAN (0x00040003), fire-and-forget.
 */
struct mtk_scan_ssid {
    uint32_t ssid_len;
    uint8_t ssid[32];
} __attribute__((packed));

struct mtk_scan_channel {
    uint8_t band;
    uint8_t channel_num;
} __attribute__((packed));

struct mtk_hw_scan_req {
    uint8_t seq_num;
    uint8_t bss_idx;
    uint8_t scan_type;
    uint8_t ssid_type;
    uint8_t ssids_num;
    uint8_t probe_req_num;
    uint8_t scan_func;
    uint8_t version;
    struct mtk_scan_ssid ssids[4];
    uint16_t probe_delay_time;
    uint16_t channel_dwell_time;
    uint16_t timeout_value;
    uint8_t channel_type;
    uint8_t channels_num;
    struct mtk_scan_channel channels[32];
    uint16_t ies_len;
    uint8_t ies[600];
    uint8_t ext_channels_num;
    uint8_t ext_ssids_num;
    uint16_t channel_min_dwell_time;
    struct mtk_scan_channel ext_channels[32];
    struct mtk_scan_ssid ext_ssids[6];
    uint8_t bssid[6];
    uint8_t random_mac[6];
    uint8_t pad[63];
    uint8_t ssid_type_ext;
} __attribute__((packed));

#ifdef AIRPORT_WCL
/* WCL can restrict a scan to an explicit channel bitmap (ic_wcl_scan_channels)
 * and request directed probes (ic_wcl_scan_ssid).  Honour both here since
 * mcuHwScanChans builds the firmware scan request. */
static bool
mtk_wcl_channel_selected(struct ieee80211com *ic, unsigned ch)
{
    if (ic == NULL || !ic->ic_wcl_scan_requested ||
        !ic->ic_wcl_scan_restricted)
        return true;
    if (ch == 0 || ch >= 256)
        return false;
    return (ic->ic_wcl_scan_channels[ch >> 3] & (1U << (ch & 7))) != 0;
}
#endif

int MtkMwx::
mcuHwScanChans(struct ieee80211com *ic, const uint8_t *chans,
               const uint8_t *bands, int n, uint16_t dwell)
{
    static struct mtk_hw_scan_req req;
    struct ieee80211_channel *c;
    int nchan = 0;

    if (fHwType == MWX_HW_MT7925 && fMt7925BringupOnly) {
        hwProp("MtkHwScan", "skipped-mt7925-bringup");
        return EIO;
    }
#ifdef AIRPORT_WCL
    bool wcl_scan;
    bool active = true;
#endif

    if (ic == NULL)
        return EINVAL;
    if (dwell == 0)
        dwell = 120;
    if (fHwType == MWX_HW_MT7925)
        return mwx7925ScanStartEx(ic, chans, bands, n, dwell);
    /* A firmware scan moves the radio off the current channel; force the
     * next mcuSetChannel() to reprogram instead of hitting the cache. */
    fCurChanValid = false;
    memset(&req, 0, sizeof(req));
    fScanSeq = (uint8_t)((fScanSeq + 1) & 0x7f);
    req.seq_num = fScanSeq;
    req.bss_idx = 0;
#ifdef AIRPORT_WCL
    wcl_scan = ic->ic_wcl_scan_requested;
    active = !wcl_scan || ic->ic_wcl_scan_active;
    /* Linux mt76_connac_mcu_hw_scan: n_ssids>0 => active probes, else
     * passive; directed SSID uses ssid_type BIT(2) + ssid_type_ext BIT(0). */
    req.scan_type = active ? 1 : 0;
    req.probe_req_num = active ? 2 : 0;
    req.version = 1;
    if (wcl_scan && active && ic->ic_wcl_scan_ssid_length > 0 &&
        ic->ic_wcl_scan_ssid_length <= 32) {
        req.ssid_type = 0x4;        /* specified SSID only */
        req.ssid_type_ext = 0x1;
        req.ssids_num = 1;
        req.ssids[0].ssid_len = htole32(ic->ic_wcl_scan_ssid_length);
        memcpy(req.ssids[0].ssid, ic->ic_wcl_scan_ssid,
               ic->ic_wcl_scan_ssid_length);
    } else {
        req.ssid_type = 0x1;        /* wildcard SSID */
        req.ssid_type_ext = 0;
        req.ssids_num = 0;
    }
#else
    /* Active wildcard scan (matches Linux: sreq->n_ssids=1 wildcard entry ->
     * scan_type=1, probe_req_num=2 so firmware sends probe requests and gets
     * unicast probe responses addressed to our MAC). Passive scan (0) only
     * sees beacons which the default MAC/BBP filters may drop. */
    req.scan_type = 1;
    req.probe_req_num = 2;
    req.version = 1;
    req.ssid_type = 0x1;        /* wildcard SSID */
    req.ssid_type_ext = 0;
    req.ssids_num = 0;
#endif

    if (chans != NULL && bands != NULL && n > 0) {
        int i;
        for (i = 0; i < n && nchan < 64; i++) {
            struct mtk_scan_channel *chan;
#ifdef AIRPORT_WCL
            if (!mtk_wcl_channel_selected(ic, chans[i]))
                continue;
#endif
            if (nchan < 32)
                chan = &req.channels[nchan];
            else
                chan = &req.ext_channels[nchan - 32];
            chan->band = bands[i] ? bands[i] : 2;
            chan->channel_num = chans[i];
            nchan++;
        }
        if (nchan <= 32) {
            req.channels_num = (uint8_t)nchan;
        } else {
            req.channels_num = 32;
            req.ext_channels_num = (uint8_t)(nchan - 32);
        }
    } else {
        for (c = &ic->ic_channels[1];
             c <= &ic->ic_channels[IEEE80211_CHAN_MAX] && nchan < 64; c++) {
            struct mtk_scan_channel *chan;
            uint8_t chnum;

            if (c->ic_flags == 0)
                continue;
            chnum = (uint8_t)ieee80211_mhz2ieee(c->ic_freq, 0);
#ifdef AIRPORT_WCL
            if (!mtk_wcl_channel_selected(ic, chnum))
                continue;
#endif
            if (nchan < 32)
                chan = &req.channels[nchan];
            else
                chan = &req.ext_channels[nchan - 32];
            chan->band = IEEE80211_IS_CHAN_2GHZ(c) ? 1 : 2;
            chan->channel_num = chnum;
            nchan++;
        }
        if (nchan <= 32) {
            req.channels_num = (uint8_t)nchan;
        } else {
            req.channels_num = 32;
            req.ext_channels_num = (uint8_t)(nchan - 32);
        }
    }
    req.channel_type = nchan ? 4 : 0;
    /* P8: keep a generous overall timeout (120ms/ch) while per-channel
     * dwell can be shortened (bgscan uses 60ms: Linux
     * MT76_CONNAC_SCAN_CHANNEL_TIME) to cut off-channel time. */
    req.timeout_value = htole16((uint16_t)(nchan * 120));
    req.channel_min_dwell_time = htole16(dwell);
    req.channel_dwell_time = htole16(dwell);
    req.scan_func |= SCAN_FUNC_SPLIT_SCAN;
    memset(req.bssid, 0xff, 6);

    return mcuSendCmd(MCU_CE_CMD_START_HW_SCAN, &req, sizeof(req)) < 0 ? EIO : 0;
}

int MtkMwx::
mcuHwScan(struct ieee80211com *ic)
{
    /* Full-channel scan uses the same 60ms per-channel dwell as bgscan
     * (Linux MT76_CONNAC_SCAN_CHANNEL_TIME); 120ms made boot/power-on and
     * post-deauth full scans take ~5-6s per pass.  Active probes still
     * reach the AP within 60ms (bgscan already uses this dwell). */
    return mcuHwScanChans(ic, NULL, NULL, 0, 60);
}

void MtkMwx::
setBgscanChannels(const uint8_t *chans, const uint8_t *bands, int n)
{
    int i;

    if (chans == NULL || bands == NULL || n <= 0) {
        fBgScanNchan = 0;
        return;
    }
    if (n > 32)
        n = 32;
    for (i = 0; i < n; i++) {
        fBgScanCh[i] = chans[i];
        fBgScanBand[i] = bands[i];
    }
    __sync_synchronize();
    fBgScanNchan = n;
}

int MtkMwx::
mcuHwScanCancel()
{
    if (fHwType == MWX_HW_MT7925)
        return mwx7925ScanCancel();
    uint8_t req[4] = { fScanSeq, 0, 0, 0 };
    return mcuSendCmd(MCU_CE_CMD_CANCEL_HW_SCAN, req, sizeof(req)) < 0 ? EIO : 0;
}

/*
 * P3 scan: drain RX data ring (ring 2, MT_RX_DATA_RING_BASE 0xd4520) and
 * count 802.11 frames (PKT_TYPE_NORMAL=2 / NORMAL_MCU=8 in HW rxd dword 0).
 * Full mwx_rx() -> ieee80211_inputm() integration comes in the next step.
 */
int MtkMwx::
rxPollDataRing()
{
    struct mtk_mwx_desc *d = (struct mtk_mwx_desc *)fDmaRx.desc.vaddr;
    struct mbuf_list batch = MBUF_LIST_INITIALIZER();
    int n = 0;
    int data_frames = 0;
    uint32_t total_frames = 0;

    if (d == NULL || fRxSlots == NULL || fDmaRx.count == 0)
        return 0;
    if (gRxHold.ml_len > 0) {
        uint64_t hnow = mach_absolute_time();
        uint64_t hage = (gRxHoldTick != 0 && hnow >= gRxHoldTick) ?
            (hnow - gRxHoldTick) / 1000ULL : 0;
        if (gRxAccumTarget == 0 || fIc == NULL ||
            fIc->ic_state != IEEE80211_S_RUN || gRxAccumTimeoutUs == 0 ||
            hage >= (uint64_t)gRxAccumTimeoutUs) {
            if (fIc != NULL && !ml_empty(&gRxHold)) {
                uint64_t ift0 = mach_absolute_time();
                if_input(&fIc->ic_if, &gRxHold);
                {
                    uint64_t ifd = mach_absolute_time() - ift0;
                    if (ifd > fIfInputDurMax)
                        fIfInputDurMax = ifd;
                }
            }
            ml_init(&gRxHold);
            gRxHoldTick = 0;
            gRxAccumFlushes++;
        }
    }
    for (;;) {
        uint32_t raw = regRead(MT_RX_DATA_RING_BASE + MT_DMA_DMA_IDX);
        uint32_t last, idx, ctrl, plen;
        uint8_t *buf;

        if (raw == 0xffffffffU) {
            /* Hung bus returns all-ones; don't turn that into a bogus index. */
            fRxBusErr++;
            break;
        }
        fRxRawDmaIdx = raw;
        last = raw % fDmaRx.count;
        idx = fDmaRx.cons;
        {
            uint32_t pend = (last + fDmaRx.count - idx) % fDmaRx.count;
            if (pend > fRxPendingMax)
                fRxPendingMax = pend;
            if (pend >= fDmaRx.count - 32)
                fRxPendHigh++;
        }
        ctrl = le32toh(d[idx].ctrl);
        fRxLastCtrl = ctrl;
        {
            bool ddone = (ctrl & MT_DMA_CTL_DMA_DONE) != 0;

            /* If the hw sets DMA_DONE (Linux non-WED MT7921 RX rings use
             * this bit), trust it over DMA_IDX: it recovers a stale index
             * and never consumes an incomplete descriptor. Otherwise fall
             * back to the OpenBSD DMA_IDX convention. */
            if (ddone) {
                if (fRxDmaDoneSeen == 0)
                    fRxDmaDoneSeen = 1;
                if (idx == last)
                    fRxDmaDoneOnly++;
            } else {
                if (idx == last)
                    break;
                if (fRxDmaDoneSeen != 0)
                    break;
                fRxIdxMismatch++;
            }
        }
        plen = (ctrl >> MT_DMA_CTL_SD_LEN0_SHIFT) & MT_DMA_CTL_SD_LEN_MASK;
        if (fRxSlots[idx].vaddr == NULL) {
            fRxAsmDrops++;
            break;
        }
        buf = (uint8_t *)fRxSlots[idx].vaddr;

        /* Release the ring entry before dispatching (see mcuPollRing). */
        {
            uint32_t p = fDmaRx.prod;
            d[p].buf0 = (uint32_t)fRxSlots[p].paddr;
            d[p].buf1 = 0;
            d[p].info = 0;
            d[p].ctrl = htole32(mtk_rx_desc_ctrl(fHwType,
                                                 MT_RX_DATA_BUF_SIZE));
            __sync_synchronize();
            fDmaRx.prod = (p + 1) % fDmaRx.count;
            regWrite(MT_RX_DATA_RING_BASE + MT_DMA_CPU_IDX, fDmaRx.prod);
        }
        fDmaRx.cons = (idx + 1) % fDmaRx.count;
        n++;

        if (plen > 0 && plen <= MT_RX_DATA_BUF_SIZE) {
            bool lastseg = (ctrl & MT_DMA_CTL_LAST_SEC0) != 0;
            uint8_t *fbuf = buf;
            uint32_t flen = plen;

            if (plen > fRxMaxLen)
                fRxMaxLen = plen;
            if (plen > MT_RX_BUF_SIZE)
                fRxBigFrames++;

            if (fRxAsmLen != 0) {
                /* Continuation fragment of a large frame (> MT_RX_BUF_SIZE):
                 * concatenate raw payload bytes until LAST_SEC0. */
                if (fRxAsmBuf == NULL || fRxAsmLen + plen > MT_RX_ASM_MAX) {
                    fRxAsmDrops++;
                    fRxAsmLen = 0;
                    fRxAsmFrags = 0;
                    continue;
                }
                memcpy(fRxAsmBuf + fRxAsmLen, buf, plen);
                fRxAsmLen += plen;
                fRxAsmFrags++;
                if (!lastseg)
                    continue;
                fbuf = fRxAsmBuf;
                flen = fRxAsmLen;
                fRxAsmFrames++;
                fRxAsmLen = 0;
                fRxAsmFrags = 0;
            } else if (!lastseg) {
                /* First fragment (descriptor buffer holds rxd + frame prefix) */
                if (fRxAsmBuf == NULL || plen > MT_RX_ASM_MAX) {
                    fRxAsmDrops++;
                    continue;
                }
                memcpy(fRxAsmBuf, buf, plen);
                fRxAsmLen = plen;
                fRxAsmFrags = 1;
                continue;
            }
            {
            uint32_t rxd0 = (uint32_t)fbuf[0] | ((uint32_t)fbuf[1] << 8) |
                            ((uint32_t)fbuf[2] << 16) | ((uint32_t)fbuf[3] << 24);
            uint32_t type = rxd0 >> 27;     /* MT_RXD0_PKT_TYPE_GET */
            uint32_t flag = (rxd0 >> 16) & 0x0f;  /* MT_RXD0_PKT_FLAG */
            fDataRxCount++;
            if (type < 16)
                fDataPtype[type]++;
            if (type == 0) {
                mtkParseTxs(fbuf, flen);
            } else if (type == 6) {
                if (fTxFreeRawLen == 0) {
                    uint32_t rn = flen < sizeof(fTxFreeRaw) ? flen : (uint32_t)sizeof(fTxFreeRaw);
                    memcpy(fTxFreeRaw, fbuf, rn);
                    fTxFreeRawLen = flen;
                }
                mtkParseTxFree(fbuf, flen);
            } else if (type == 2 || type == 8 || (type == 7 && flag == 0x1)) {
                uint64_t lt0 = mach_absolute_time();
                fDataRxFrames++;
                if (gRxAccumTarget > 0) {
                    rxParseFrame(fbuf, flen, MT_RX_DATA_RING_BASE, &gRxHold);
                    {
                        uint64_t ld = mach_absolute_time() - lt0;
                        fRxLoopDurSum += ld;
                        if (ld > fRxLoopDurMax)
                            fRxLoopDurMax = ld;
                        fRxLoopN++;
                    }
                    if (gRxHold.ml_len > 0 && gRxHoldTick == 0)
                        gRxHoldTick = mach_absolute_time();
                    if (gRxHold.ml_len > gRxAccumMaxBatch)
                        gRxAccumMaxBatch = gRxHold.ml_len;
                    if ((int)gRxHold.ml_len >= gRxAccumTarget) {
                        uint64_t ift0 = mach_absolute_time();
                        if (fIc != NULL && !ml_empty(&gRxHold))
                            if_input(&fIc->ic_if, &gRxHold);
                        ml_init(&gRxHold);
                        gRxHoldTick = 0;
                        gRxAccumFlushes++;
                        {
                            uint64_t ifd = mach_absolute_time() - ift0;
                            if (ifd > fIfInputDurMax)
                                fIfInputDurMax = ifd;
                        }
                    }
                    total_frames++;
                    if (total_frames >= (fRxPollMax > 0 ?
                                         (uint32_t)fRxPollMax : 256U))
                        break;
                    continue;
                }
                rxParseFrame(fbuf, flen, MT_RX_DATA_RING_BASE, &batch);
                {
                    uint64_t ld = mach_absolute_time() - lt0;
                    fRxLoopDurSum += ld;
                    if (ld > fRxLoopDurMax)
                        fRxLoopDurMax = ld;
                    fRxLoopN++;
                }
                /* Bound work per poll (Linux NAPI budget ~64): a sustained
                 * AP burst previously kept this loop busy for ~567ms
                 * (1730 frames), delaying if_input/TCP ACKs and letting the
                 * RX ring fill.  Keep one if_input flush per call so TCP ACK
                 * coalescing is unchanged; remaining frames are drained on
                 * the next 100us poll. */
                data_frames++;
                total_frames++;
                if (data_frames >= (fRxBudget > 0 ? (int)fRxBudget : 64)) {
                    data_frames = 0;
                    if (fIc != NULL && !ml_empty(&batch)) {
                        uint64_t ift0 = mach_absolute_time();
                        if_input(&fIc->ic_if, &batch);
                        /* if_input() consumes mbufs via inputPacket() but
                         * MBUF_LIST_FOREACH never unlinks them from the
                         * list; reset the (now dangling) list head/tail so
                         * the next rxParseFrame() does not create a list
                         * with stale entries (double-input -> panic). */
                        ml_init(&batch);
                        {
                            uint64_t ifd = mach_absolute_time() - ift0;
                            if (ifd > fIfInputDurMax)
                                fIfInputDurMax = ifd;
                        }
                    }
                }
                if (total_frames >= (fRxPollMax > 0 ?
                                     (uint32_t)fRxPollMax : 256U))
                    break;
            }
            }
        } else if (fRxAsmLen != 0) {
            /* empty/invalid descriptor while assembling: drop partial frame */
            fRxAsmDrops++;
            fRxAsmLen = 0;
            fRxAsmFrags = 0;
        }
    }
    if (gRxAccumTarget == 0 && fIc != NULL && !ml_empty(&batch)) {
        uint64_t ift0 = mach_absolute_time();
        if_input(&fIc->ic_if, &batch);
        ml_init(&batch);
        {
            uint64_t ifd = mach_absolute_time() - ift0;
            if (ifd > fIfInputDurMax)
                fIfInputDurMax = ifd;
        }
    }
    fRxRingCalls++;
    if (n > 0) {
        fRxNonEmptyCalls++;
        fRxBatchSum += (uint32_t)n;
        if ((uint32_t)n > fRxBatchMax)
            fRxBatchMax = (uint32_t)n;
    }
    return n;
}

static uint32_t mtk_get_data_mode(uint32_t info)
{
    uint32_t mode = DL_MODE_NEED_RSP;
    if (info == PATCH_SEC_NOT_SUPPORT)
        return mode;
    switch (info & PATCH_SEC_ENC_TYPE_MASK) {
    case PATCH_SEC_ENC_TYPE_PLAIN:
        break;
    case PATCH_SEC_ENC_TYPE_AES:
        mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
        mode |= (info << DL_MODE_KEY_IDX_SHIFT) & DL_MODE_KEY_IDX_MASK;
        break;
    case PATCH_SEC_ENC_TYPE_SCRAMBLE:
        mode |= DL_MODE_ENCRYPT | DL_CONFIG_ENCRY_MODE_SEL | DL_MODE_RESET_SEC_IV;
        break;
    default:
        break;
    }
    return mode;
}

static uint32_t mtk_gen_dl_mode(uint8_t feature_set)
{
    uint32_t ret = DL_MODE_NEED_RSP;
    if (feature_set & FW_FEATURE_SET_ENCRYPT)
        ret |= (DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV);
    if (feature_set & FW_FEATURE_ENCRY_MODE)
        ret |= DL_CONFIG_ENCRY_MODE_SEL;
    ret |= feature_set & FW_FEATURE_SET_KEY_IDX_MASK;
    return ret;
}

/*
 * P10-2s: MT7925 firmware download helper, following Linux
 * mt792x_load_firmware()/mt76_connac2_load_patch()/load_ram() and the
 * macOS-verified WTLWireless MtkFw.cpp sequence:
 *   restart NIC_POWER_CTRL (no wait) -> poll FW_PWR_ON (timeout only warns)
 *   -> PATCH_SEM_CONTROL get (IS_DL=1 skips patch, NOT_DL=2 downloads,
 *      otherwise fail) -> patch sections via Mwx7925Fw helpers + raw
 *      FW_SCATTER chunks -> PATCH_FINISH_REQ -> SEM_RELEASE (must be 3)
 *   -> RAM regions (NON_DL skipped, override collected) -> FW_START_REQ
 *   -> poll N9_RDY 1500ms -> parse trailer/version.
 * CONNAC2 path in mwxLoadFirmware() is untouched.
 */
int MtkMwx::
mwxLoadFirmwareMt7925(const uint8_t *praw, uint32_t prawlen,
                      const uint8_t *fwraw, uint32_t fwrawlen,
                      char *step, size_t stepSize,
                      char *fwver, size_t fwverSize,
                      char *fwverraw, size_t fwverrawSize,
                      char *fwverdate, size_t fwverdateSize,
                      uint32_t *patchRegionsOut)
{
    int rv = 0;
    bool semHeld = false;
    uint32_t nPatch = 0, nRam = 0, i;
    struct Mwx7925FwTrailerInfo ti;
    uint32_t override = 0, option = 0;

    if (patchRegionsOut != NULL)
        *patchRegionsOut = 0;
    if (fwver != NULL && fwverSize > 0)
        fwver[0] = '\0';
    if (fwverraw != NULL && fwverrawSize > 0)
        fwverraw[0] = '\0';
    if (fwverdate != NULL && fwverdateSize > 0)
        fwverdate[0] = '\0';

    /* mt76_connac_mcu_restart(): NIC_POWER_CTRL(0x04) {1,0,0,0}, no wait. */
    {
        uint8_t pmreq[4] = { 1, 0, 0, 0 };
        (void)mcuSendCmdNoWait(MWX7925_MCU_CMD(MWX7925_MCU_CMD_NIC_POWER_CTRL),
                               pmreq, sizeof(pmreq));
    }
    if (regPoll(MT_CONN_ON_MISC, MWX7925_TOP_MISC2_FW_PWR_ON,
                MWX7925_TOP_MISC2_FW_PWR_ON, 1000) != 0) {
        MTK_ERR("%s: MT7925 FW_PWR_ON poll timeout, continuing\n", __FUNCTION__);
    }

    rv = mcuSemCtrl(true);
    if (rv == 1) {
        /* PATCH_IS_DL: ROM patch already downloaded; skip patch section and
         * go straight to RAM (Linux mt76_connac2_load_patch early return). */
        nPatch = 0;
        rv = 0;
    } else if (rv == 0) {
        semHeld = true;
        if (!mwx7925FwValidatePatch(praw, prawlen, &nPatch)) {
            snprintf(step, stepSize, "patch-bad");
            rv = EINVAL;
            goto done;
        }
        for (i = 0; i < nPatch; i++) {
            struct Mwx7925PatchSecInfo si;
            uint8_t req[12];
            uint32_t mode;

            if (!mwx7925FwPatchSecParse(praw, prawlen, i, &si) ||
                (si.type & MWX7925_PATCH_SEC_TYPE_MASK) !=
                    MWX7925_PATCH_SEC_TYPE_INFO) {
                snprintf(step, stepSize, "patch-sec%u", (unsigned)i);
                rv = EINVAL;
                goto done;
            }
            mode = mwx7925FwPatchDataMode(si.secKeyIdx);
            mwx7925FwFillInitDownloadReq(req, si.addr, si.len, mode);
            rv = mcuSendWait(mwx7925FwInitDownloadCmd(si.addr), req,
                             sizeof(req), NULL);
            if (rv != 0) {
                snprintf(step, stepSize, "patch-dl%u", (unsigned)i);
                goto done;
            }
            rv = mcuSendFirmwareMt7925(praw + si.offs, si.len, 4096);
            if (rv != 0) {
                snprintf(step, stepSize, "patch-send%u", (unsigned)i);
                goto done;
            }
        }
        rv = mcuStartPatch();
        if (rv != 0) {
            snprintf(step, stepSize, "patch-start");
            goto done;
        }
        rv = mcuSemCtrl(false);
        semHeld = false;
        if (rv != 0) {
            snprintf(step, stepSize, "sem-release");
            goto done;
        }
    } else {
        snprintf(step, stepSize, "sem-get:%d", rv);
        goto done;
    }

    /* ---- RAM code ---- */
    if (!mwx7925FwValidateRam(fwraw, fwrawlen, NULL, NULL) ||
        !mwx7925FwParseTrailer(fwraw, fwrawlen, &ti)) {
        snprintf(step, stepSize, "fw-bad");
        rv = EINVAL;
        goto done;
    }
    if (fwverraw != NULL)
        strlcpy(fwverraw, ti.fwVer, fwverrawSize);
    if (fwverdate != NULL)
        strlcpy(fwverdate, ti.buildDate, fwverdateSize);
    if (fwver != NULL) {
        bool placeholder = true;
        for (int k = 0; k < 10; k++) {
            char c = fwverraw != NULL ? fwverraw[k] : '\0';
            if (c != '\0' && c != '_' && c != ' ' && c != '0') {
                placeholder = false;
                break;
            }
        }
        if (placeholder && fwverdate != NULL && fwverdate[0] != '\0')
            strlcpy(fwver, fwverdate, fwverSize);
        else if (fwverraw != NULL)
            strlcpy(fwver, fwverraw, fwverSize);
        else
            fwver[0] = '\0';
    }
    strlcpy(fFwVer, fwver != NULL ? fwver : "", sizeof(fFwVer));
    strlcpy(fFwBuild, fwverdate != NULL ? fwverdate : "", sizeof(fFwBuild));
    if (fwverraw != NULL)
        hwProp("MtkFwVerRaw", fwverraw);
    if (fwverdate != NULL && fwverdate[0] != '\0')
        hwProp("MtkFwBuild", fwverdate);

    if (!mwx7925FwRamStartParams(fwraw, fwrawlen, &override, &option)) {
        snprintf(step, stepSize, "fw-bad");
        rv = EINVAL;
        goto done;
    }
    nRam = ti.nRegion;
    for (i = 0; i < nRam; i++) {
        struct Mwx7925FwRegionInfo ri;
        uint8_t req[12];
        uint32_t mode;

        if (!mwx7925FwRamRegion(fwraw, fwrawlen, i, &ri)) {
            snprintf(step, stepSize, "fw-region%u", (unsigned)i);
            rv = EINVAL;
            goto done;
        }
        if (ri.featureSet & MWX7925_FW_FEATURE_NON_DL)
            continue;
        mode = mwx7925FwRamDlMode(ri.featureSet, false);
        mwx7925FwFillInitDownloadReq(req, ri.addr, ri.len, mode);
        rv = mcuSendWait(mwx7925FwInitDownloadCmd(ri.addr), req,
                         sizeof(req), NULL);
        if (rv != 0) {
            snprintf(step, stepSize, "fw-dl%u", (unsigned)i);
            goto done;
        }
        rv = mcuSendFirmwareMt7925(fwraw + ri.dataOffset, ri.len, 4096);
        if (rv != 0) {
            snprintf(step, stepSize, "fw-send%u", (unsigned)i);
            goto done;
        }
    }
    {
        uint8_t req[8];
        mwx7925FwFillStartReq(req, override, option);
        rv = mcuSendWait(MWX7925_MCU_CMD(MWX7925_MCU_CMD_FW_START_REQ),
                         req, sizeof(req), NULL);
        if (rv != 0) {
            snprintf(step, stepSize, "fw-start");
            goto done;
        }
    }
    if (regPoll(MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY,
                MT_TOP_MISC2_FW_N9_RDY, 1500) != 0) {
        snprintf(step, stepSize, "fw-ready-timeout");
        rv = ETIMEDOUT;
        goto done;
    }
    rv = 0;
    if (patchRegionsOut != NULL)
        *patchRegionsOut = nPatch;

done:
    if (semHeld)
        (void)mcuSemCtrl(false);
    return rv;
}

int MtkMwx::
mwxLoadFirmware()
{
    OSData *pdat = NULL, *fwdat = NULL;
    uint8_t *praw = NULL, *fwraw = NULL;
    uint32_t prawlen, fwrawlen, n_region, override = 0, option = 0;
    uint32_t offset = 0;
    int rv = 0, i;
    char step[24] = "ok";
    char fwver[16];
    char fwverraw[11];
    char fwverdate[16];
    const struct mtk_patch_hdr *hdr;
    const struct mtk_fw_trailer *fwhdr;
    bool semHeld = false;

    hwProp("MtkFw", "probing");
    if (!fDmaInited || !fRxFilled) {
        hwProp("MtkFw", "unavailable:no-dma");
        return ENXIO;
    }
    if (fPmHandshakeFailed) {
        /* MCU firmware is still resident from a previous boot (N9_RDY set)
         * but the CONN_ON LPCTL handshake is stuck.  Take WFSYS ownership via
         * TOP_LPCR (Linux mt7921e_driver_own), try the Linux
         * mt76_connac_mcu_restart command (MCU_CMD_NIC_POWER_CTRL=0x4,
         * power_mode=1) over the initialized MCU TX ring, then retry the
         * CONN_ON handshake.  If the handshake still fails, fall through to
         * a forced firmware patch/RAM download (WFSYS was just reset by
         * attach and TOP_LPCR ownership is held). */
        uint8_t pmreq[4] = { 1, 0, 0, 0 };
        uint32_t m0 = regRead(MT_CONN_ON_MISC);
        uint32_t l0 = regRead(MT_CONN_ON_LPCTL);
        uint32_t m1 = m0, l1 = l0, m2 = m0, l2 = l0;
        uint32_t tcpu0 = 0, tdma0 = 0, tcpu1 = 0, tdma1 = 0, wcfg = 0;
        int lprv, rseq, t, rf2 = -1, rd2 = -1;
        char rdg[300];

        (void)regRead(MT_TOP_LPCR_HOST_BAND0);
        regWrite(MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_DRV_OWN);
        IODelay(5 * 1000);
        lprv = regPoll(MT_TOP_LPCR_HOST_BAND0, 0, MT_TOP_LPCR_HOST_FW_OWN, 500);
        tcpu0 = regRead(MT_TX_MCU_RING_BASE + MT_DMA_CPU_IDX);
        tdma0 = regRead(MT_TX_MCU_RING_BASE + MT_DMA_DMA_IDX);
        rseq = mcuSendCmd(0x00000004, pmreq, sizeof(pmreq));
        for (t = 0; t < 150; t++) {
            IODelay(2 * 1000);
            (void)mcuPollRx();
            m1 = regRead(MT_CONN_ON_MISC);
            if ((m1 & MT_TOP_MISC2_FW_N9_RDY) != MT_TOP_MISC2_FW_N9_RDY)
                break;
        }
        l1 = regRead(MT_CONN_ON_LPCTL);
        tcpu1 = regRead(MT_TX_MCU_RING_BASE + MT_DMA_CPU_IDX);
        tdma1 = regRead(MT_TX_MCU_RING_BASE + MT_DMA_DMA_IDX);
        wcfg = regRead(MT_WFDMA0_GLO_CFG);
        rf2 = mcuFwPmctrl();
        if (rf2 == 0)
            rd2 = mcuDrvPmctrl();
        l2 = regRead(MT_CONN_ON_LPCTL);
        m2 = regRead(MT_CONN_ON_MISC);
        snprintf(rdg, sizeof(rdg),
                 "restart lpcr=%d seq=%d n9=%08x>%08x lp=%08x>%08x>%08x misc2=%08x fw=%d drv=%d it=%d "
                 "txmcu=%u/%u>%u/%u wcfg=%08x",
                 lprv, rseq, m0, m1, l0, l1, l2, m2, rf2, rd2, t,
                 tcpu0, tdma0, tcpu1, tdma1, wcfg);
        hwProp("MtkRecoveryDiag", rdg);
        XYLog("%s: %s\n", __FUNCTION__, rdg);
        if (rf2 == 0 && rd2 == 0)
            fPmHandshakeFailed = false;
        /* else: keep fPmHandshakeFailed=true and force firmware download */
    }
    /* Do not skip firmware download when N9_RDY is set: attach always runs a
     * WFSYS reset first, so a still-set N9_RDY after that reset means stale
     * CONN_INFRA status (e.g. dead firmware from a previous boot), not a
     * usable running image.  Always reprogram from the ROM patch path. */
    /* this read is needed to make interrupts work (mwx_load_firmware) */
    (void)regRead(MT_TOP_LPCR_HOST_BAND0);
    regWrite(MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_DRV_OWN);
    if (regPoll(MT_TOP_LPCR_HOST_BAND0, 0, MT_TOP_LPCR_HOST_FW_OWN, 5000) != 0) {
        snprintf(step, sizeof(step), "drv-own");
        rv = ETIMEDOUT;
        goto done;
    }
    regRmw(MT_PCIE_MAC_PM, MT_PCIE_MAC_PM_L0S_DIS, MT_PCIE_MAC_PM_L0S_DIS);

    {
        const char *pname = mwxFwPatchName(fHwType);
        const char *fname = mwxFwRamName(fHwType);
        hwProp("MtkFwSel", pname);
        pdat = getFWDescByName(pname);
        fwdat = getFWDescByName(fname);
        if (pdat == NULL || fwdat == NULL) {
            snprintf(step, sizeof(step), "no-fw-data");
            rv = ENOENT;
            goto done;
        }
    }
    prawlen = (uint32_t)pdat->getLength() * 4;
    praw = (uint8_t *)malloc(prawlen, 0, 0);
    fwrawlen = (uint32_t)fwdat->getLength() * 4;
    fwraw = (uint8_t *)malloc(fwrawlen, 0, 0);
    if (praw == NULL || fwraw == NULL) {
        snprintf(step, sizeof(step), "fw-alloc");
        rv = ENOMEM;
        goto done;
    }
    if (!uncompressFirmware(praw, &prawlen, (unsigned char *)pdat->getBytesNoCopy(),
                            (uint)pdat->getLength()) ||
        !uncompressFirmware(fwraw, &fwrawlen, (unsigned char *)fwdat->getBytesNoCopy(),
                            (uint)fwdat->getLength())) {
        snprintf(step, sizeof(step), "uncompress");
        rv = EINVAL;
        goto done;
    }

    if (fHwType == MWX_HW_MT7925) {
        rv = mwxLoadFirmwareMt7925(praw, prawlen, fwraw, fwrawlen,
                                   step, sizeof(step), fwver, sizeof(fwver),
                                   fwverraw, sizeof(fwverraw),
                                   fwverdate, sizeof(fwverdate), &n_region);
        if (rv == 0) {
            const uint8_t *clcp = NULL;
            uint32_t clclen = 0;
            hwProp("MtkFwVer", fwver);
            if (mwx7925FwFindClcRegion(fwraw, fwrawlen, &clcp, &clclen) &&
                clclen > 0u) {
                uint8_t *copy = (uint8_t *)malloc(clclen, 0, 0);
                if (copy != NULL) {
                    memcpy(copy, clcp, clclen);
                    if (fMt7925Clc != NULL)
                        ::free(fMt7925Clc);
                    fMt7925Clc = copy;
                    fMt7925ClcLen = clclen;
                    hwProp("MtkMt7925ClcFw", "ok");
                } else {
                    hwProp("MtkMt7925ClcFw", "unavailable:alloc");
                }
            } else {
                hwProp("MtkMt7925ClcFw", "unavailable:missing");
            }
            XYLog("%s: MT7925 firmware loaded (ver %.10s, patch regions=%u clc=%u)\n",
                  __FUNCTION__, fwver, n_region, (unsigned)fMt7925ClcLen);
        }
        goto done;
    }

    rv = mcuSemCtrl(true);
    if (rv != 0) {
        char dg[256];
        char hdrhex[28];
        int j;
        struct mtk_mwx_desc *r4 = (struct mtk_mwx_desc *)fDmaRxMcu.desc.vaddr;
        struct mtk_mwx_desc *r0 = (struct mtk_mwx_desc *)fDmaRxFwdl.desc.vaddr;
        snprintf(step, sizeof(step), "sem-get:%d", rv);
        if (fMcuDbgSet) {
            for (j = 0; j < (int)sizeof(fMcuDbgHdr); j++)
                snprintf(hdrhex + j * 2, 3, "%02x", fMcuDbgHdr[j]);
        } else {
            hdrhex[0] = '\0';
        }
        if (r4 != NULL) {
            snprintf(dg, sizeof(dg),
                     "tx[cpu=%u dma=%u] r0[cpu=%u dma=%u c0=%08x] r4[cpu=%u dma=%u c0=%08x] sta=%08x ena=%08x swdef=%08x len=%u hdr=%s",
                     regRead(MT_TX_MCU_RING_BASE + MT_DMA_CPU_IDX),
                     regRead(MT_TX_MCU_RING_BASE + MT_DMA_DMA_IDX),
                     regRead(MT_RX_FWDL_RING_BASE + MT_DMA_CPU_IDX),
                     regRead(MT_RX_FWDL_RING_BASE + MT_DMA_DMA_IDX),
                     r0 != NULL ? le32toh(r0[0].ctrl) : 0,
                     regRead(MT_RX_MCU_RING_BASE + MT_DMA_CPU_IDX),
                     regRead(MT_RX_MCU_RING_BASE + MT_DMA_DMA_IDX),
                     le32toh(r4[0].ctrl),
                     regRead(MT_WFDMA0_HOST_INT_STA),
                     regRead(MT_WFDMA0_HOST_INT_ENA),
                     regRead(MT_SWDEF_MODE),
                     fMcuDbgLen, hdrhex);
            hwProp("MtkMcuDiag", dg);
        }
        goto done;
    }
    semHeld = true;

    if (prawlen < sizeof(struct mtk_patch_hdr)) {
        snprintf(step, sizeof(step), "patch-short");
        rv = EINVAL;
        goto done;
    }
    hdr = (const struct mtk_patch_hdr *)praw;
    n_region = mtk_be32(&hdr->desc.n_region);
    if (prawlen < sizeof(struct mtk_patch_hdr) + n_region * sizeof(struct mtk_patch_sec)) {
        snprintf(step, sizeof(step), "patch-short2");
        rv = EINVAL;
        goto done;
    }
    for (i = 0; i < (int)n_region; i++) {
        const struct mtk_patch_sec *sec =
            (const struct mtk_patch_sec *)(praw + sizeof(struct mtk_patch_hdr) +
                                           (size_t)i * sizeof(struct mtk_patch_sec));
        uint32_t type = mtk_be32(&sec->type) & PATCH_SEC_TYPE_MASK;
        uint32_t addr = mtk_be32(&sec->info.addr);
        uint32_t len = mtk_be32(&sec->info.len);
        uint32_t offs = mtk_be32(&sec->offs);
        uint32_t sec_info = mtk_be32(&sec->info.sec_key_idx);
        uint32_t mode;
        const uint8_t *dl;

        if (type != PATCH_SEC_TYPE_INFO || offs > prawlen || len > prawlen - offs) {
            snprintf(step, sizeof(step), "patch-sec%d", i);
            rv = EINVAL;
            goto done;
        }
        dl = praw + offs;
        mode = mtk_get_data_mode(sec_info);
        rv = mcuInitDownload(addr, len, mode);
        if (rv != 0) {
            snprintf(step, sizeof(step), "patch-dl%d", i);
            goto done;
        }
        rv = mcuSendFirmware(dl, len, 4096);
        if (rv != 0) {
            snprintf(step, sizeof(step), "patch-send%d", i);
            goto done;
        }
    }
    IODelay(5000);
    rv = mcuStartPatch();
    if (rv != 0) {
        snprintf(step, sizeof(step), "patch-start");
        goto done;
    }
    rv = mcuSemCtrl(false);
    semHeld = false;
    if (rv != 0) {
        snprintf(step, sizeof(step), "sem-release");
        goto done;
    }

    /* ---- RAM code (WM firmware) ---- */
    if (fwrawlen < sizeof(struct mtk_fw_trailer)) {
        snprintf(step, sizeof(step), "fw-short");
        rv = EINVAL;
        goto done;
    }
    fwhdr = (const struct mtk_fw_trailer *)(fwraw + fwrawlen - sizeof(struct mtk_fw_trailer));
    memset(fwverraw, 0, sizeof(fwverraw));
    memcpy(fwverraw, fwhdr->fw_ver, 10);
    fwverraw[10] = '\0';
    memset(fwverdate, 0, sizeof(fwverdate));
    memcpy(fwverdate, fwhdr->build_date,
           sizeof(fwhdr->build_date) < sizeof(fwverdate) - 1 ?
           sizeof(fwhdr->build_date) : sizeof(fwverdate) - 1);
    fwverdate[sizeof(fwverdate) - 1] = '\0';
    {
        /* Newer MediaTek RAM-code images carry the placeholder version
         * string "____000000" and only the build_date field (YYYYMMDDhhmmss)
         * distinguishes firmware releases.  Prefer a real fw_ver, otherwise
         * fall back to build_date so system_profiler/IO80211 report a
         * meaningful firmware version instead of "____000000". */
        bool placeholder = true;
        for (int k = 0; k < 10; k++) {
            char c = fwverraw[k];
            if (c != '\0' && c != '_' && c != ' ' && c != '0') {
                placeholder = false;
                break;
            }
        }
        if (placeholder && fwverdate[0] != '\0')
            strlcpy(fwver, fwverdate, sizeof(fwver));
        else
            strlcpy(fwver, fwverraw, sizeof(fwver));
    }
    strlcpy(fFwVer, fwver, sizeof(fFwVer));
    strlcpy(fFwBuild, fwverdate, sizeof(fFwBuild));
    hwProp("MtkFwVerRaw", fwverraw);
    if (fwverdate[0] != '\0')
        hwProp("MtkFwBuild", fwverdate);
    n_region = fwhdr->n_region;
    if (fwrawlen < sizeof(struct mtk_fw_trailer) + (size_t)n_region * sizeof(struct mtk_fw_region)) {
        snprintf(step, sizeof(step), "fw-short2");
        rv = EINVAL;
        goto done;
    }
    for (i = 0; i < (int)n_region; i++) {
        const struct mtk_fw_region *region =
            (const struct mtk_fw_region *)((const uint8_t *)fwhdr -
                (size_t)(n_region - i) * sizeof(struct mtk_fw_region));
        uint32_t addr = mtk_le32(&region->addr);
        uint32_t len = mtk_le32(&region->len);
        uint8_t feat = region->feature_set;
        uint32_t mode = mtk_gen_dl_mode(feat);
        uint32_t payload_max = fwrawlen - (uint32_t)sizeof(struct mtk_fw_trailer) -
                               n_region * (uint32_t)sizeof(struct mtk_fw_region);

        if (offset > payload_max || len > payload_max - offset) {
            snprintf(step, sizeof(step), "fw-region%d", i);
            rv = EINVAL;
            goto done;
        }
        if (feat & FW_FEATURE_OVERRIDE_ADDR)
            override = addr;
        if (feat & FW_FEATURE_NON_DL) {
            offset += len;
            continue;
        }
        rv = mcuInitDownload(addr, len, mode);
        if (rv != 0) {
            snprintf(step, sizeof(step), "fw-dl%d", i);
            goto done;
        }
        rv = mcuSendFirmware(fwraw + offset, len, 4096);
        if (rv != 0) {
            snprintf(step, sizeof(step), "fw-send%d", i);
            goto done;
        }
        offset += len;
    }
    if (override != 0)
        option |= FW_START_OVERRIDE;
    rv = mcuStartFirmware(override, option);
    if (rv != 0) {
        snprintf(step, sizeof(step), "fw-start");
        goto done;
    }
    if (regPoll(MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY, MT_TOP_MISC2_FW_N9_RDY, 1500) != 0) {
        snprintf(step, sizeof(step), "fw-ready-timeout");
        rv = ETIMEDOUT;
        goto done;
    }
    rv = 0;
    hwProp("MtkFwVer", fwver);
    XYLog("%s: firmware loaded (ver %.10s, patch regions=%u)\n", __FUNCTION__, fwver, n_region);

done:
    if (semHeld)
        (void)mcuSemCtrl(false);
    if (rv == 0) {
        fFwLoaded = true;
        hwProp("MtkFw", "ok");
    } else {
        char diag[64];
        snprintf(diag, sizeof(diag), "unavailable:%s", step);
        hwProp("MtkFw", diag);
        MTK_ERR("%s: firmware download failed at %s (rv=%d)\n", __FUNCTION__, step, rv);
    }
    if (praw != NULL) ::free(praw);
    if (fwraw != NULL) ::free(fwraw);
    OSSafeReleaseNULL(pdat);
    OSSafeReleaseNULL(fwdat);
    return rv;
}
