//
//  _mbuf.cpp
//  itlwm
//
//  Created by qcwap on 2020/6/14.
//  Copyright © 2020 钟先耀. All rights reserved.
//
/*
* Copyright (C) 2020  钟先耀
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/

#include <sys/_mbuf.h>
extern "C" {
#include <net/bpf.h>
}
#include <IOKit/IOCommandGate.h>
#include <HAL/MtkTcpDiag.h>
#include <mach/mach_time.h>

MtkTcpRxDiag gMtkTcpRx;
MtkTcpTxDiag gMtkTcpTx;
MtkIcmpDiag gMtkIcmp;
MtkBurstEntry gMtkBurst[MTK_BURST_N];
uint32_t gMtkBurstHead;

extern "C" {
uint32_t gMtkDelivOk, gMtkDelivDup, gMtkDelivGap, gMtkDelivBack, gMtkDelivMiss;
static uint32_t gMtkDelivLastSn;
static uint32_t gMtkDelivValid;
void mtk_diag_deliv_sn(uint16_t sn)
{
    if (gMtkDelivValid) {
        int32_t d = (int32_t)((sn - gMtkDelivLastSn) & 0xfff);
        if (d > 0x800) d -= 0x1000;
        if (d == 1)
            gMtkDelivOk++;
        else if (d == 0)
            gMtkDelivDup++;
        else if (d > 0) {
            gMtkDelivGap++;
            gMtkDelivMiss += (uint32_t)(d - 1);
        } else
            gMtkDelivBack++;
    }
    gMtkDelivLastSn = sn;
    gMtkDelivValid = 1;
}
uint64_t gMtkDecDurSum, gMtkDecDurMax, gMtkIfInDurSum, gMtkIfInDurMax;
uint32_t gMtkDecN, gMtkIfInN;
uint64_t mtk_diag_now_ns(void)
{
    return mach_absolute_time();
}
void mtk_diag_dec_note(uint64_t t0)
{
    uint64_t d = mach_absolute_time() - t0;
    if (d > gMtkDecDurMax)
        gMtkDecDurMax = d;
    gMtkDecDurSum += d;
    gMtkDecN++;
}
}

struct MtkTcpFlow {
    uint32_t sip, dip;
    uint16_t sport, dport;
    uint32_t expected;
    uint32_t last_use;
    uint8_t used;
};
#define MTK_TCP_FLOW_N 64
static MtkTcpFlow gMtkTcpFlows[MTK_TCP_FLOW_N];
static uint32_t gMtkTcpFlowTick;

static inline uint16_t mtk_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t mtk_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int
mtk_tcp_parse(const uint8_t *p, size_t len, uint32_t *seq, uint32_t *ack,
              uint16_t *win, uint8_t *flags, uint32_t *payload,
              uint32_t *flow_sip, uint32_t *flow_dip,
              uint16_t *flow_sport, uint16_t *flow_dport,
              int *win_scale)
{
    if (p == NULL || len < 14)
        return 0;
    if (mtk_be16(p + 12) != 0x0800)
        return 0;
    const uint8_t *ip = p + 14;
    size_t iplen_avail = len - 14;
    if (iplen_avail < 20 || (ip[0] >> 4) != 4)
        return 0;
    size_t ihl = (size_t)(ip[0] & 0x0f) * 4;
    uint32_t tot = mtk_be16(ip + 2);
    if (ihl < 20 || iplen_avail < ihl || ip[9] != 6 || tot < ihl + 20)
        return 0;
    if ((size_t)tot > iplen_avail) {
        gMtkTcpRx.clamped_len++;
        tot = (uint32_t)iplen_avail;
    }
    const uint8_t *tcp = ip + ihl;
    size_t tlen = (size_t)tot - ihl;
    if (tlen < 20)
        return 0;
    size_t thl = (size_t)((tcp[12] >> 4) & 0x0f) * 4;
    if (thl < 20 || tlen < thl)
        return 0;
    *seq = mtk_be32(tcp + 4);
    *ack = mtk_be32(tcp + 8);
    *win = mtk_be16(tcp + 14);
    *flags = tcp[13];
    *payload = (uint32_t)(tlen - thl);
    *flow_sip = mtk_be32(ip + 12);
    *flow_dip = mtk_be32(ip + 16);
    *flow_sport = mtk_be16(tcp);
    *flow_dport = mtk_be16(tcp + 2);
    *win_scale = -1;
    if (thl > 20) {
        size_t off = 20;
        while (off + 1 < thl) {
            uint8_t kind = tcp[off];
            if (kind == 0)
                break;
            if (kind == 1) {
                off++;
                continue;
            }
            if (off + 2 > thl)
                break;
            uint8_t olen = tcp[off + 1];
            if (olen < 2 || off + olen > thl)
                break;
            if (kind == 3 && olen >= 3)
                *win_scale = (int)tcp[off + 2];
            off += olen;
        }
    }
    return 1;
}

static int
mtk_icmp_parse(const uint8_t *p, size_t len, uint8_t *type)
{
    if (p == NULL || len < 14)
        return 0;
    if (mtk_be16(p + 12) != 0x0800)
        return 0;
    const uint8_t *ip = p + 14;
    size_t avail = len - 14;
    if (avail < 20 || (ip[0] >> 4) != 4 || ip[9] != 1)
        return 0;
    size_t ihl = (size_t)(ip[0] & 0x0f) * 4;
    uint32_t tot = mtk_be16(ip + 2);
    if (ihl < 20 || avail < ihl + 8 || tot < ihl + 8)
        return 0;
    if ((size_t)tot > avail)
        tot = (uint32_t)avail;
    *type = ip[ihl];
    return 1;
}

int
mtk_icmp_diag_is_req_pkt(const uint8_t *p, size_t len)
{
    uint8_t type = 0;
    if (!mtk_icmp_parse(p, len, &type))
        return 0;
    return type == 8;   /* echo request */
}

void
mtk_icmp_diag_reply_pkt(const uint8_t *p, size_t len)
{
    uint8_t type = 0;
    if (!mtk_icmp_parse(p, len, &type) || type != 0)
        return;         /* echo reply */
    uint64_t now = mach_absolute_time();
    gMtkIcmp.reply_tick = now;
    if (gMtkIcmp.req_tick == 0)
        return;
    uint64_t dt = now > gMtkIcmp.req_tick ? now - gMtkIcmp.req_tick : 0;
    uint64_t tx = 0, tail = dt;
    if (gMtkIcmp.txdone_tick != 0 && gMtkIcmp.txdone_tick >= gMtkIcmp.req_tick) {
        tx = gMtkIcmp.txdone_tick - gMtkIcmp.req_tick;
        tail = now > gMtkIcmp.txdone_tick ? now - gMtkIcmp.txdone_tick : 0;
    }
    gMtkIcmp.count++;
    if (gMtkIcmp.req_status) {
        gMtkIcmp.st_n++;
        gMtkIcmp.st_sum += dt;
        if (dt > gMtkIcmp.st_max) gMtkIcmp.st_max = dt;
    } else {
        gMtkIcmp.nost_n++;
        gMtkIcmp.nost_sum += dt;
        if (dt > gMtkIcmp.nost_max) gMtkIcmp.nost_max = dt;
    }
    if (gMtkIcmp.hw_have_txs && gMtkIcmp.hw_have_rx) {
        int32_t hd = (int32_t)(gMtkIcmp.reply_hw_ts - gMtkIcmp.txs_hw_ts);
        gMtkIcmp.last_hw_delta_us = hd;
        gMtkIcmp.hw_n++;
        if (hd > gMtkIcmp.max_hw_delta_us)
            gMtkIcmp.max_hw_delta_us = hd;
        if (dt > 50000000ULL)
            gMtkIcmp.slow_hw_delta_us = hd;
        else
            gMtkIcmp.fast_hw_delta_us = hd;
    }
    gMtkIcmp.last_internal = dt;
    if (dt > gMtkIcmp.max_internal) gMtkIcmp.max_internal = dt;
    gMtkIcmp.last_tx = tx;
    if (tx > gMtkIcmp.max_tx) gMtkIcmp.max_tx = tx;
    {
        uint64_t host_us_now = now / 1000ULL;
        uint32_t req_us32 = (uint32_t)(gMtkIcmp.req_tick / 1000ULL);
        int32_t off = 0;
        if (gMtkIcmp.own_bcn_tick != 0) {
            uint32_t bcn_us32 = (uint32_t)(gMtkIcmp.own_bcn_tick / 1000ULL);
            off = (int32_t)(bcn_us32 - gMtkIcmp.own_bcn_hw_ts);
        }
        gMtkIcmp.tsf_off_us = off;
        if (gMtkIcmp.hw_have_txs && gMtkIcmp.hw_have_rx) {
            gMtkIcmp.tx_pre_us = (int32_t)gMtkIcmp.txs_hw_ts -
                                 ((int32_t)req_us32 - off);
            gMtkIcmp.rx_post_us = ((int32_t)(uint32_t)host_us_now - off) -
                                  (int32_t)gMtkIcmp.reply_hw_ts;
            if (gMtkIcmp.tsf_off_n > 0 && gMtkIcmp.icmp_kick_us >= 0) {
                int32_t kick_host = (int32_t)(req_us32 +
                                     (uint32_t)gMtkIcmp.icmp_kick_us);
                gMtkIcmp.tx_pre_kick_us = kick_host -
                    gMtkIcmp.tsf_off_min_us - (int32_t)gMtkIcmp.txs_hw_ts;
                gMtkIcmp.rx_post_min_us = (int32_t)(uint32_t)host_us_now -
                    gMtkIcmp.tsf_off_min_us - (int32_t)gMtkIcmp.reply_hw_ts;
            } else {
                gMtkIcmp.tx_pre_kick_us = 0;
                gMtkIcmp.rx_post_min_us = 0;
            }
        } else {
            gMtkIcmp.tx_pre_us = 0;
            gMtkIcmp.rx_post_us = 0;
        }
    }
    gMtkIcmp.last_tail = tail;
    if (tail > gMtkIcmp.max_tail) gMtkIcmp.max_tail = tail;
    {
        uint64_t bd = 0;
        if (gMtkIcmp.bcn_tick != 0 && now >= gMtkIcmp.bcn_tick) {
            bd = now - gMtkIcmp.bcn_tick;
            gMtkIcmp.last_bcn_delta = bd;
            if (bd > gMtkIcmp.max_bcn_delta)
                gMtkIcmp.max_bcn_delta = bd;
        }
        {
            uint64_t od = 0;
            bool tim_new = gMtkIcmp.own_bcn_tim_count >
                           gMtkIcmp.req_own_tim_count;
            if (gMtkIcmp.own_bcn_tick != 0 && now >= gMtkIcmp.own_bcn_tick) {
                od = now - gMtkIcmp.own_bcn_tick;
                gMtkIcmp.last_own_delta = od;
            }
            if (gMtkIcmp.hw_have_rx && gMtkIcmp.own_bcn_hw_ts != 0) {
                int32_t ph = (int32_t)(gMtkIcmp.reply_hw_ts -
                                       gMtkIcmp.own_bcn_hw_ts);
                int32_t mph = ph % 102400;
                if (mph < 0)
                    mph += 102400;
                gMtkIcmp.reply_phase_us = mph;
                if (dt > 50000000ULL)
                    gMtkIcmp.slow_phase_us = mph;
                else
                    gMtkIcmp.fast_phase_us = mph;
            }
            if (dt > 50000000ULL && gMtkIcmp.hw_have_rx) {
                if (gMtkIcmp.slow_hw_ts != 0) {
                    gMtkIcmp.slow_period_us =
                        gMtkIcmp.reply_hw_ts - gMtkIcmp.slow_hw_ts;
                    gMtkIcmp.slow_bcn_delta = gMtkIcmp.own_bcn_count -
                        gMtkIcmp.last_slow_bcn_count;
                    gMtkIcmp.slow_period_n++;
                }
                gMtkIcmp.slow_hw_ts = gMtkIcmp.reply_hw_ts;
                gMtkIcmp.last_slow_bcn_count = gMtkIcmp.own_bcn_count;
            }
            if (dt > 50000000ULL) {   /* > 50ms (ns ticks on x86) */
                gMtkIcmp.slow_count++;
                if (gMtkIcmp.bcn_tick != 0 && bd < 5000000ULL)
                    gMtkIcmp.slow_bcn_aligned++;
                if (od != 0 && od < 5000000ULL)
                    gMtkIcmp.slow_own_aligned++;
                if (tim_new)
                    gMtkIcmp.slow_tim_set++;
            } else {
                if (od != 0 && od < 5000000ULL)
                    gMtkIcmp.fast_own_aligned++;
                if (tim_new)
                    gMtkIcmp.fast_tim_set++;
            }
        }
    }
    gMtkIcmp.req_tick = 0;
    gMtkIcmp.pending = 0;
}

void
mtk_tcp_diag_rx_pkt(const uint8_t *p, size_t len)
{
    uint32_t seq, ack, payload, sip, dip;
    uint16_t win, sport, dport;
    uint8_t flags;
    int wscale;

    if (!mtk_tcp_parse(p, len, &seq, &ack, &win, &flags, &payload,
                       &sip, &dip, &sport, &dport, &wscale))
        return;
    gMtkTcpRx.frames++;
    gMtkTcpRx.last_seq = seq;
    gMtkTcpRx.last_ack = ack;
    gMtkTcpRx.last_win = win;
    gMtkTcpRx.last_len = payload;
    if (wscale >= 0 && (flags & 0x02) && payload == 0)
        gMtkTcpRx.win_scale = (uint8_t)wscale;

    /* Track connections even for pure SYN/SYN-ACK/FIN/RST so reused 5-tuples
     * do not look like giant sequence gaps, and use a 64-entry LRU table
     * (the old 16-entry fixed table never evicted stale connections). */
    uint32_t ftick = ++gMtkTcpFlowTick;
    MtkTcpFlow *fl = NULL;
    int freeidx = -1, lruidx = 0;
    uint32_t lru_tick = 0xffffffffU;
    for (int i = 0; i < MTK_TCP_FLOW_N; i++) {
        MtkTcpFlow *f = &gMtkTcpFlows[i];
        if (f->used && f->sip == sip && f->dip == dip &&
            f->sport == sport && f->dport == dport) {
            fl = f;
            break;
        }
        if (!f->used) {
            if (freeidx < 0)
                freeidx = i;
        } else if (f->last_use < lru_tick) {
            lru_tick = f->last_use;
            lruidx = i;
        }
    }
    bool syn = (flags & 0x02) != 0;
    if (fl != NULL && syn) {
        /* New connection reusing an old tuple: reset expected sequence. */
        fl->expected = seq + 1;
        fl->last_use = ftick;
    }
    if (fl == NULL) {
        int idx = freeidx >= 0 ? freeidx : lruidx;
        fl = &gMtkTcpFlows[idx];
        fl->sip = sip;
        fl->dip = dip;
        fl->sport = sport;
        fl->dport = dport;
        fl->expected = seq + (syn ? 1U : 0U);
        fl->last_use = ftick;
        fl->used = 1;
        gMtkTcpRx.flows++;
    }
    if (payload == 0) {
        if (flags & (0x01 | 0x04)) /* FIN or RST: release tuple */
            fl->used = 0;
        return;
    }
    fl->last_use = ftick;
    gMtkTcpRx.data_frames++;
    gMtkTcpRx.bytes += payload;

    uint32_t end = seq + payload;
    if (seq == fl->expected) {
        gMtkTcpRx.in_order++;
        fl->expected = end;
    } else if (seq > fl->expected) {
        uint32_t dist = seq - fl->expected;
        gMtkTcpRx.gap_events++;
        gMtkTcpRx.gap_bytes += dist;
        if (dist == 1452)
            gMtkTcpRx.gap_dist_1452++;
        else if ((dist % 1452) == 0)
            gMtkTcpRx.gap_dist_multi++;
        else
            gMtkTcpRx.gap_dist_other++;
        gMtkTcpRx.last_gap_dist = dist;
        gMtkTcpRx.last_gap_payload = payload;
        fl->expected = end;
    } else {
        if (end <= fl->expected) {
            gMtkTcpRx.dup_events++;
            gMtkTcpRx.dup_bytes += payload;
        } else {
            gMtkTcpRx.overlap_events++;
            fl->expected = end;
        }
    }
    if (flags & (0x01 | 0x04))
        fl->used = 0;
}

void
mtk_tcp_diag_tx_pkt(const uint8_t *p, size_t len)
{
    uint32_t seq, ack, payload, sip, dip;
    uint16_t win, sport, dport;
    uint8_t flags;
    int wscale;

    if (!mtk_tcp_parse(p, len, &seq, &ack, &win, &flags, &payload,
                       &sip, &dip, &sport, &dport, &wscale))
        return;
    gMtkTcpTx.frames++;
    if (wscale >= 0 && (flags & 0x02) && payload == 0 && !(flags & 0x10))
        gMtkTcpTx.win_scale = (uint8_t)wscale;
    if (payload > 0) {
        gMtkTcpTx.data_frames++;
        gMtkTcpTx.bytes += payload;
    }
    if (payload == 0 && (flags & 0x10)) {
        gMtkTcpTx.acks++;
        if (gMtkTcpTx.win_min == 0 || win < gMtkTcpTx.win_min)
            gMtkTcpTx.win_min = win;
        if (win > gMtkTcpTx.win_max)
            gMtkTcpTx.win_max = win;
        gMtkTcpTx.win_last = win;
        gMtkTcpTx.last_ack = ack;
    }
}

extern IOCommandGate *gMtkCommandGate;

struct network_header {
    char pad[0x48];
};

static IOReturn _if_input(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    mbuf_t m;
    bool isEmpty = true;
    struct _ifnet *ifq = (struct _ifnet *)arg0;
    struct mbuf_list *ml = (struct mbuf_list *)arg1;
#ifdef MTK_DIAG
    uint64_t i0 = mach_absolute_time();
#endif

    MBUF_LIST_FOREACH(ml, m) {
        if (ifq->iface == NULL) {
            panic("%s ifq->iface == NULL!!!\n", __FUNCTION__);
            break;
        }
        if (m == NULL) {
            XYLog("%s m == NULL!!!\n", __FUNCTION__);
            continue;
        }
        //        XYLog("%s %d 啊啊啊啊 ifq->iface->inputPacket(m) hdr_len=%d len=%d\n", __FUNCTION__, __LINE__, mbuf_pkthdr_len(m), mbuf_len(m));
        isEmpty = false;
        {
            size_t mlen = mbuf_pkthdr_len(m);
            if (mlen < 14)
                mlen = mbuf_len(m);
            if (mlen >= 14) {
                if (mbuf_len(m) >= mlen && mbuf_data(m) != NULL) {
#ifdef MTK_DIAG
                    mtk_tcp_diag_rx_pkt((const uint8_t *)mbuf_data(m), mlen);
#endif
                    mtk_icmp_diag_reply_pkt((const uint8_t *)mbuf_data(m), mlen);
                } else if (mlen <= 2048) {
                    uint8_t tmp[2048];
#ifdef MTK_DIAG
                    gMtkTcpRx.copydata_path++;
#endif
                    if (mbuf_copydata(m, 0, mlen, tmp) == 0) {
#ifdef MTK_DIAG
                        mtk_tcp_diag_rx_pkt(tmp, mlen);
#endif
                        mtk_icmp_diag_reply_pkt(tmp, mlen);
                    }
                }
            }
        }
        ifq->iface->inputPacket(m, 0, IONetworkInterface::kInputOptionQueuePacket);
        if (ifq->netStat != NULL) {
            ifq->netStat->inputPackets++;
        }
    }
    if (!isEmpty) {
        ifq->iface->flushInputQueue();
    }
#ifdef MTK_DIAG
    {
        uint64_t d = mach_absolute_time() - i0;
        if (d > gMtkIfInDurMax)
            gMtkIfInDurMax = d;
        gMtkIfInDurSum += d;
        gMtkIfInN++;
    }
#endif
    return kIOReturnSuccess;
}

int if_input(struct _ifnet *ifq, struct mbuf_list *ml)
{
    return gMtkCommandGate->runAction((IOCommandGate::Action)_if_input, ifq, ml);
}

