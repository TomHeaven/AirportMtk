/*
 * mtk_mwx_var.h — MT7922 softc skeleton (P2 draft, not compiled yet).
 *
 * Mirrors OpenBSD mwx(4) struct mwx_softc (if_mwx.c:295) reduced to what the
 * kext needs. See PORTING-NOTES.md for the mapping of bus_space/bus_dma/taskq
 * to IOKit + itl80211 shims.
 */
#ifndef MTK_MWX_VAR_H
#define MTK_MWX_VAR_H

#include <net80211/ieee80211_var.h>

/* queue kinds: tx, tx-mcu, tx-fwdl; rx, rx-mcu, rx-fwdl (same order as mwx) */
#define MTK_MWX_NQUEUES 6
#define MTK_MWX_TXWI_MAX 512

struct mtk_mwx_queue {
    uint32_t        mq_regbase;   /* WFDMA ring base register */
    u_int           mq_count;
    u_int           mq_prod;
    u_int           mq_cons;
    void           *mq_desc;      /* descriptor ring (DMA) — IOBufferMemoryDescriptor */
    void           *mq_data;
    void           *mq_map;
};

struct mtk_mwx_hw_capa {
    int8_t          has_2ghz;
    int8_t          has_5ghz;
    int8_t          has_6ghz;
    uint8_t         antenna_mask;
    uint8_t         num_streams;
};

struct mtk_mwx_softc {
    struct ieee80211com     sc_ic;
    enum { MTK_HW_MT7922 = 0 } sc_hwtype;

    struct mtk_mwx_queue    sc_txq, sc_txmcuq, sc_txfwdlq;
    struct mtk_mwx_queue    sc_rxq, sc_rxmcuq, sc_rxfwdlq;

    /* MMIO window (BAR0) */
    IOMemoryMap            *sc_mem_map;
    volatile uint32_t      *sc_mem;
    uint32_t                sc_mems;

    int (*sc_newstate)(struct ieee80211com *, enum ieee80211_state, int);
    struct task             sc_newstate_task;
    struct task             sc_scan_task;
    struct timeout          sc_reset_to;

    uint32_t                sc_flags;
    uint32_t                sc_mcu_seq;
    uint8_t                 sc_lladdr[IEEE80211_ADDR_LEN];  /* from efuse (B8) */
    char                    sc_alpha2[4];
    struct mtk_mwx_hw_capa  sc_capa;
};

#endif /* MTK_MWX_VAR_H */
