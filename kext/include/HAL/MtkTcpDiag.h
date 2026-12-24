#ifndef MtkTcpDiag_h
#define MtkTcpDiag_h

#include <stdint.h>
#include <stddef.h>

struct MtkTcpRxDiag {
    uint32_t frames;
    uint32_t data_frames;
    uint32_t bytes;
    uint32_t in_order;
    uint32_t gap_events;
    uint32_t gap_bytes;
    uint32_t dup_events;
    uint32_t dup_bytes;
    uint32_t overlap_events;
    uint32_t gap_dist_1452;
    uint32_t gap_dist_multi;
    uint32_t gap_dist_other;
    uint32_t last_gap_dist;
    uint32_t last_gap_payload;
    uint32_t clamped_len;
    uint32_t copydata_path;
    uint32_t flows;
    uint32_t last_seq;
    uint32_t last_ack;
    uint16_t last_win;
    uint32_t last_len;
    uint8_t win_scale;
};

struct MtkTcpTxDiag {
    uint32_t frames;
    uint32_t data_frames;
    uint32_t bytes;
    uint32_t acks;
    uint16_t win_min;
    uint16_t win_max;
    uint16_t win_last;
    uint32_t last_ack;
    uint8_t win_scale;
};

struct MtkIcmpDiag {
    uint32_t count;
    uint32_t pending;
    uint32_t req_len;
    uint64_t req_tick;
    uint64_t txdone_tick;
    uint64_t reply_tick;
    uint64_t last_internal;
    uint64_t max_internal;
    uint64_t last_tx;
    uint64_t max_tx;
    uint64_t last_tail;
    uint64_t max_tail;
    uint64_t bcn_tick;          /* host tick of last received beacon */
    uint64_t last_bcn_delta;    /* reply_tick - bcn_tick */
    uint64_t max_bcn_delta;
    uint32_t slow_count;        /* internal > 50ms */
    uint32_t slow_bcn_aligned;  /* slow replies within 5ms after a beacon */
    /* P5 own-BSS beacon/TIM tracking (BSSID = associated AP) */
    uint32_t own_bcn_count;
    uint32_t own_bcn_tim_count; /* own beacons with TIM bit set for our AID */
    uint32_t own_bcn_dtim_count;
    uint64_t own_bcn_tick;
    uint64_t own_bcn_min_gap;
    uint64_t own_bcn_max_gap;
    uint64_t own_bcn_last_gap;
    uint64_t last_own_delta;    /* reply - last own-AP beacon */
    uint32_t req_own_bcn_count;
    uint32_t req_own_tim_count;
    uint32_t slow_own_aligned;  /* slow reply <5ms after own-AP beacon */
    uint32_t fast_own_aligned;
    uint32_t slow_tim_set;      /* own TIM bit set between req and slow reply */
    uint32_t fast_tim_set;
    /* P5 TXS vs TXFREE timing (small data frames only) */
    uint64_t txs_tick;
    uint64_t last_txs_lat;      /* req_tick -> TXS processed */
    uint64_t max_txs_lat;
    uint32_t txs_count;
    /* Own beacon arrival gap buckets (ns ticks) */
    uint32_t own_bcn_gap_lt80;
    uint32_t own_bcn_gap_80_120;
    uint32_t own_bcn_gap_120_180;
    uint32_t own_bcn_gap_gt180;
    /* Last own TIM IE fields (AID bitmap debugging) */
    uint32_t last_tim_aid, last_tim_bctrl, last_tim_dcnt, last_tim_set;
    /* Hardware timestamp comparison: TXS w[4] vs RX group2 timestamp */
    uint32_t txs_hw_ts;
    uint32_t reply_hw_ts;
    uint32_t hw_have_txs;
    uint32_t hw_have_rx;
    int32_t last_hw_delta_us;
    int32_t slow_hw_delta_us;
    int32_t fast_hw_delta_us;
    int32_t max_hw_delta_us;
    uint32_t hw_n;
    /* Beacon hardware-phase / slow-period timing + TXS flags */
    uint32_t own_bcn_hw_ts;
    uint32_t own_bcn_hw_gap;
    uint32_t own_bcn_hw_min;
    uint32_t own_bcn_hw_max;
    int32_t reply_phase_us;
    int32_t slow_phase_us;
    int32_t fast_phase_us;
    uint32_t slow_hw_ts;
    uint32_t slow_period_us;
    uint32_t slow_bcn_delta;
    uint32_t slow_period_n;
    uint32_t last_slow_bcn_count;
    uint32_t txs_ps_flag;
    uint32_t txs_txdelay_us;
    uint32_t txs_raw0;
    /* TSF/host decomposition of the last ping (microseconds) */
    int32_t tsf_off_us;   /* host_us - TSF_us at last own beacon */
    int32_t tx_pre_us;    /* req submit -> TX air (TSF) */
    int32_t rx_post_us;   /* reply RX air (TSF) -> host processed */
    /* Direct hardware TSF samples around the last ping */
    uint32_t icmp_req_tsf_lo;    /* TSF right after TX ring submit */
    uint32_t icmp_reply_tsf_lo;  /* TSF when reply frame parsed */
    uint32_t icmp_reply_hw_ts;   /* GROUP2 hw ts of reply frame */
    /* TX submit path latency split (host microseconds) */
    int32_t icmp_kick_us;        /* req_tick -> TX ring CPU_IDX write */
    int32_t icmp_dma_us;         /* kick -> DMA_IDX reached prod (spin poll) */
    int32_t icmp_dma_first_us;   /* kick -> DMA_IDX first changed */
    /* Own-beacon hardware/host offset min/max (us, 32-bit wrapped) */
    uint32_t tsf_off_n;
    int32_t tsf_off_min_us;
    int32_t tsf_off_max_us;
    int32_t off_ref;
    uint32_t off_ref_valid, off_rej;
    int32_t tx_pre_kick_us;      /* kick_host - off_min - txs_hw_ts */
    int32_t rx_post_min_us;      /* host_parse - off_min - reply_hw_ts */
    /* A/B: ping RTT with vs without TX_STATUS_HOST (small data frame) */
    uint32_t req_status;         /* 1 if current ping requested TX_STATUS_HOST */
    uint32_t st_n, nost_n;
    uint64_t st_sum, st_max, nost_sum, nost_max;
    /* Poll phase at reply / ping TXS processing */
    uint32_t reply_poll_gap_us;
    uint32_t reply_poll_age_us;
    uint32_t txs_poll_gap_us;
};

/* Marker-based TX burst recorder: UDP payload starting "MTBX" to port 9999
 * triggers TX_STATUS_HOST and records submit/TXS hw timestamp deltas. */
#define MTK_BURST_N 16
struct MtkBurstEntry {
    uint32_t submit_us;   /* host us32 just before mwxTxFrame */
    uint32_t txs_hw;      /* TXS w[4] hardware timestamp */
    uint32_t parse_us;    /* host us32 when TXS parsed */
    uint32_t free_us;     /* host us32 when TXFREE for this msdu parsed */
    uint32_t dma_us;      /* spin-measured WFDMA fetch latency (20us res) */
    uint16_t txdel;       /* TXS w[2] & 0xffff */
    uint16_t free_rc;     /* TXFREE rc field (retry count) */
    uint16_t pid;
    uint8_t done;
    uint8_t valid;
    uint8_t freed;
    int8_t qidx;          /* forced LTX queue index, -1 = normal */
};
extern MtkBurstEntry gMtkBurst[MTK_BURST_N];
extern uint32_t gMtkBurstHead;

extern MtkTcpRxDiag gMtkTcpRx;
extern MtkTcpTxDiag gMtkTcpTx;
extern MtkIcmpDiag gMtkIcmp;
void mtk_tcp_diag_rx_pkt(const uint8_t *p, size_t len);
void mtk_tcp_diag_tx_pkt(const uint8_t *p, size_t len);
void mtk_icmp_diag_reply_pkt(const uint8_t *p, size_t len);
int mtk_icmp_diag_is_req_pkt(const uint8_t *p, size_t len);

#endif
