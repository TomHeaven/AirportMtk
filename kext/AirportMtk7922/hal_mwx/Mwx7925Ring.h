/*
 * Mwx7925Ring.h — P10 Connac3 (MT7925) PCIe DMA ring descriptor and index
 * helpers.
 *
 * Field layouts cross-checked against:
 *   - OpenBSD sys/dev/pci/if_mwxreg.h `struct mwx_desc` and
 *     MT_DMA_CTL_* (SD_LEN0/1 14-bit masks, LAST_SEC0/1, BURST, DMA_DONE);
 *   - OpenBSD if_mwx.c `mwx_queue_reset` / `mwx_buf_fill` /
 *     `mwx_dma_txwi_enqueue` (MT7925 RX buffers omit LAST_SEC0; TXWI+TXP
 *     64-byte buffer descriptor carries LAST_SEC0);
 *   - Linux mt76-dma.c `mt76_dma_add_rx_buf` / `mt76_dma_add_buf` /
 *     `mt76_dma_kick_queue` / `mt76_dma_sync_idx` / `mt76_dma_get_buf`
 *     and mt76-dma.c fill loop (`queued < ndesc - 1`) plus the TX queue
 *     space check (`queued + slots >= ndesc - 1` rejects).
 *
 * The 16-byte ring descriptor layout (little-endian in DMA memory):
 *   offset 0  buf0  (LE32, low 32 bits of buffer 0 DMA address)
 *   offset 4  ctrl  (LE32: len1 bits 0..13, LAST_SEC1 bit14, BURST bit15,
 *                    len0 bits 16..29, LAST_SEC0 bit30, DMA_DONE bit31)
 *   offset 8  buf1  (LE32, low 32 bits of buffer 1 DMA address)
 *   offset 12 info  (LE32)
 *
 * The reference headers do not define the Linux SDP0_H/SDP1_H high-address
 * bits (Linux mt76.h is not present in the workspace), and OpenBSD mwx
 * asserts DMA addresses fit in 32 bits; builders therefore reject addresses
 * above 4 GiB rather than silently truncating.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925Ring_h
#define Mwx7925Ring_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

#define MWX7925_RING_DESC_BYTES         16u
#define MWX7925_RING_DESC_DWORDS        4u
#define MWX7925_RING_DESC_BUF0_OFF      0u
#define MWX7925_RING_DESC_CTRL_OFF      4u
#define MWX7925_RING_DESC_BUF1_OFF      8u
#define MWX7925_RING_DESC_INFO_OFF      12u

/* ctrl word (mt76_desc->ctrl) */
#define MWX7925_DMA_CTL_SD_LEN_MASK     0x3fffu
#define MWX7925_DMA_CTL_SD_LEN1_SHIFT   0u
#define MWX7925_DMA_CTL_SD_LEN1_MASK    (MWX7925_DMA_CTL_SD_LEN_MASK << 0)
#define MWX7925_DMA_CTL_LAST_SEC1       (1u << 14)
#define MWX7925_DMA_CTL_BURST           (1u << 15)
#define MWX7925_DMA_CTL_SD_LEN0_SHIFT   16u
#define MWX7925_DMA_CTL_SD_LEN0_MASK    (MWX7925_DMA_CTL_SD_LEN_MASK << 16)
#define MWX7925_DMA_CTL_LAST_SEC0       (1u << 30)
#define MWX7925_DMA_CTL_DMA_DONE        (1u << 31)
#define MWX7925_DMA_LEN_MAX             MWX7925_DMA_CTL_SD_LEN_MASK

struct Mwx7925RingDesc {
    uint32_t buf0;
    uint32_t ctrl;
    uint32_t buf1;
    uint32_t info;
};

struct Mwx7925RingBuf {
    uint64_t addr;
    uint32_t len;
};

struct Mwx7925RingState {
    uint32_t ndesc;
    uint32_t head;      /* producer index (CPU) */
    uint32_t tail;      /* consumer index (CPU) */
    uint32_t queued;    /* occupied descriptors */
};

static inline uint32_t
mwx7925DmaCtl(uint32_t len0, uint32_t len1, bool last0, bool last1,
              bool burst, bool done)
{
    uint32_t v = ((len0 & MWX7925_DMA_CTL_SD_LEN_MASK) <<
                  MWX7925_DMA_CTL_SD_LEN0_SHIFT) |
                 ((len1 & MWX7925_DMA_CTL_SD_LEN_MASK) <<
                  MWX7925_DMA_CTL_SD_LEN1_SHIFT);
    if (last0)
        v |= MWX7925_DMA_CTL_LAST_SEC0;
    if (last1)
        v |= MWX7925_DMA_CTL_LAST_SEC1;
    if (burst)
        v |= MWX7925_DMA_CTL_BURST;
    if (done)
        v |= MWX7925_DMA_CTL_DMA_DONE;
    return v;
}

static inline uint32_t
mwx7925DmaCtlLen0(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_SD_LEN0_MASK) >>
           MWX7925_DMA_CTL_SD_LEN0_SHIFT;
}

static inline uint32_t
mwx7925DmaCtlLen1(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_SD_LEN1_MASK) >>
           MWX7925_DMA_CTL_SD_LEN1_SHIFT;
}

static inline bool
mwx7925DmaCtlLast0(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_LAST_SEC0) != 0u;
}

static inline bool
mwx7925DmaCtlLast1(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_LAST_SEC1) != 0u;
}

static inline bool
mwx7925DmaCtlBurst(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_BURST) != 0u;
}

static inline bool
mwx7925DmaCtlDone(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_DMA_DONE) != 0u;
}

/* RX dequeue "more descriptors in this packet": !LAST_SEC0. */
static inline bool
mwx7925DmaCtlMore(uint32_t ctrl)
{
    return (ctrl & MWX7925_DMA_CTL_LAST_SEC0) == 0u;
}

/* Reset state: Linux/OpenBSD set ctrl = DMA_DONE, other words zero. */
static inline void
mwx7925RingDescReset(struct Mwx7925RingDesc *d)
{
    if (!d)
        return;
    d->buf0 = 0;
    d->ctrl = MWX7925_DMA_CTL_DMA_DONE;
    d->buf1 = 0;
    d->info = 0;
}

/*
 * Single-buffer TX descriptor (MT7925 TXWI+TXP 64-byte buffer, OpenBSD
 * mwx_dma_txwi_enqueue): buf0=addr, len0=len, LAST_SEC0, buf1=0, info=0.
 */
static inline bool
mwx7925RingDescTx1(struct Mwx7925RingDesc *d, uint64_t addr, uint32_t len)
{
    if (!d || addr > 0xffffffffull || len == 0u ||
        len > MWX7925_DMA_LEN_MAX)
        return false;
    d->buf0 = (uint32_t)addr;
    d->ctrl = mwx7925DmaCtl(len, 0u, true, false, false, false);
    d->buf1 = 0;
    d->info = 0;
    return true;
}

/*
 * Single-buffer RX descriptor for MT7925: buf0=addr, len0=len, no LAST_SEC0
 * (Linux mt76_dma_add_rx_buf does not set it; OpenBSD mwx_buf_fill sets
 * LAST_SEC0 only for non-MT7925 hardware), buf1=0, info=0.
 */
static inline bool
mwx7925RingDescRx(struct Mwx7925RingDesc *d, uint64_t addr, uint32_t len)
{
    if (!d || addr > 0xffffffffull || len == 0u ||
        len > MWX7925_DMA_LEN_MAX)
        return false;
    d->buf0 = (uint32_t)addr;
    d->ctrl = mwx7925DmaCtl(len, 0u, false, false, false, false);
    d->buf1 = 0;
    d->info = 0;
    return true;
}

/*
 * Build ceil(nbufs/2) descriptors for nbufs buffers (Linux mt76_dma_add_buf
 * / OpenBSD mwx_queue_push): each descriptor holds two buffers (buf0/len0,
 * buf1/len1); LAST_SEC0 is set on a final odd single buffer, LAST_SEC1 on
 * the second buffer of a final even pair.  buf1/info stay zero when unused.
 * All inputs are validated before any output is written; *usedDescs is set
 * to 0 on failure.
 */
static inline bool
mwx7925RingDescBuild(struct Mwx7925RingDesc *descs, uint32_t capDescs,
                     const struct Mwx7925RingBuf *bufs, uint32_t nbufs,
                     uint32_t *usedDescs)
{
    uint32_t need, i, d;

    if (usedDescs)
        *usedDescs = 0;
    if (!descs || !bufs || nbufs == 0u)
        return false;
    need = (nbufs + 1u) / 2u;
    if (capDescs < need)
        return false;
    for (i = 0; i < nbufs; i++) {
        if (bufs[i].addr > 0xffffffffull)
            return false;
        if (bufs[i].len == 0u || bufs[i].len > MWX7925_DMA_LEN_MAX)
            return false;
    }

    for (d = 0; d < need; d++) {
        uint32_t i0 = d * 2u;
        uint32_t addr0 = (uint32_t)bufs[i0].addr;
        uint32_t len0 = bufs[i0].len;
        uint32_t addr1 = 0, len1 = 0;
        bool last0 = false, last1 = false;
        struct Mwx7925RingDesc *desc = &descs[d];

        if (i0 + 1u < nbufs) {
            addr1 = (uint32_t)bufs[i0 + 1u].addr;
            len1 = bufs[i0 + 1u].len;
        }
        if (i0 == nbufs - 1u)
            last0 = true;
        else if (i0 == nbufs - 2u)
            last1 = true;

        desc->buf0 = addr0;
        desc->ctrl = mwx7925DmaCtl(len0, len1, last0, last1, false, false);
        desc->buf1 = addr1;
        desc->info = 0;
    }
    if (usedDescs)
        *usedDescs = need;
    return true;
}

static inline void
mwx7925RingDescPack(const struct Mwx7925RingDesc *d,
                    uint8_t out[MWX7925_RING_DESC_BYTES])
{
    if (!d || !out)
        return;
    mwx7925PutLe32(out + MWX7925_RING_DESC_BUF0_OFF, d->buf0);
    mwx7925PutLe32(out + MWX7925_RING_DESC_CTRL_OFF, d->ctrl);
    mwx7925PutLe32(out + MWX7925_RING_DESC_BUF1_OFF, d->buf1);
    mwx7925PutLe32(out + MWX7925_RING_DESC_INFO_OFF, d->info);
}

static inline bool
mwx7925RingDescUnpack(const uint8_t in[MWX7925_RING_DESC_BYTES],
                      struct Mwx7925RingDesc *d)
{
    if (!in || !d)
        return false;
    d->buf0 = mwx7925GetLe32(in + MWX7925_RING_DESC_BUF0_OFF);
    d->ctrl = mwx7925GetLe32(in + MWX7925_RING_DESC_CTRL_OFF);
    d->buf1 = mwx7925GetLe32(in + MWX7925_RING_DESC_BUF1_OFF);
    d->info = mwx7925GetLe32(in + MWX7925_RING_DESC_INFO_OFF);
    return true;
}

/* ---- ring index state -------------------------------------------------- */
static inline bool
mwx7925RingInit(struct Mwx7925RingState *r, uint32_t ndesc)
{
    if (!r || ndesc < 2u || ndesc > 0xffffu)
        return false;
    r->ndesc = ndesc;
    r->head = 0;
    r->tail = 0;
    r->queued = 0;
    return true;
}

/* (base + offset) mod ndesc; returns 0 for null/zero ring/base out of range. */
static inline uint32_t
mwx7925RingIndex(const struct Mwx7925RingState *r, uint32_t base,
                 uint32_t offset)
{
    if (!r || r->ndesc == 0u || base >= r->ndesc)
        return 0u;
    return (uint32_t)(((uint64_t)base + (uint64_t)offset) % r->ndesc);
}

/*
 * Linux reset sync: read dma_idx (fallback 0 when out of range), set
 * head = tail = dma_idx and queued = 0.  Returns the applied index.
 */
static inline uint32_t
mwx7925RingSyncFromDma(struct Mwx7925RingState *r, uint32_t dmaIdx)
{
    uint32_t idx;
    if (!r || r->ndesc == 0u)
        return 0u;
    idx = (dmaIdx < r->ndesc) ? dmaIdx : 0u;
    r->head = idx;
    r->tail = idx;
    r->queued = 0;
    return idx;
}

/*
 * RX fill space: Linux fills while queued < ndesc - 1 (one descriptor is
 * kept empty to distinguish full/empty).  Returns the number of descriptors
 * that may still be filled, 0 when the ring is full.
 */
static inline uint32_t
mwx7925RingRxFreeSlots(const struct Mwx7925RingState *r)
{
    if (!r || r->ndesc < 2u || r->queued >= r->ndesc - 1u)
        return 0u;
    return r->ndesc - 1u - r->queued;
}

/*
 * RX fill enqueue: advance head by slots descriptors if they fit within
 * ndesc - 1 occupied descriptors.
 */
static inline bool
mwx7925RingEnqueueRx(struct Mwx7925RingState *r, uint32_t slots,
                     uint32_t *firstIdx)
{
    uint32_t freeSlots;
    if (!r || slots == 0u)
        return false;
    freeSlots = mwx7925RingRxFreeSlots(r);
    if (slots > freeSlots)
        return false;
    if (firstIdx)
        *firstIdx = r->head;
    r->head = (uint32_t)(((uint64_t)r->head + slots) % r->ndesc);
    r->queued += slots;
    return true;
}

/*
 * TX enqueue space: mirrors Linux TX queue check `queued + slots >=
 * ndesc - 1` rejecting, i.e. the TX ring may hold at most ndesc - 2
 * descriptors.  Returns the maximum slots that can be enqueued now.
 */
static inline uint32_t
mwx7925RingTxFreeSlots(const struct Mwx7925RingState *r)
{
    if (!r || r->ndesc < 3u || r->queued >= r->ndesc - 2u)
        return 0u;
    return r->ndesc - 2u - r->queued;
}

static inline bool
mwx7925RingCanEnqueueTx(const struct Mwx7925RingState *r, uint32_t slots)
{
    if (!r || slots == 0u)
        return false;
    return slots <= mwx7925RingTxFreeSlots(r);
}

static inline bool
mwx7925RingEnqueueTx(struct Mwx7925RingState *r, uint32_t slots,
                     uint32_t *firstIdx)
{
    if (!mwx7925RingCanEnqueueTx(r, slots))
        return false;
    if (firstIdx)
        *firstIdx = r->head;
    r->head = (uint32_t)(((uint64_t)r->head + slots) % r->ndesc);
    r->queued += slots;
    return true;
}

/* Consume up to queued descriptors from tail (TX cleanup / RX dequeue). */
static inline bool
mwx7925RingConsume(struct Mwx7925RingState *r, uint32_t slots,
                   uint32_t *firstIdx)
{
    if (!r || slots == 0u || slots > r->queued)
        return false;
    if (firstIdx)
        *firstIdx = r->tail;
    r->tail = (uint32_t)(((uint64_t)r->tail + slots) % r->ndesc);
    r->queued -= slots;
    return true;
}

/*
 * RX pending check: hardware dma_idx is valid, buffers are queued and the
 * device index has moved past tail (Linux mt76_dma_rx_poll checks
 * `tail != dma_idx`).
 */
static inline bool
mwx7925RingDmaPending(const struct Mwx7925RingState *r, uint32_t dmaIdx)
{
    if (!r || r->ndesc == 0u || dmaIdx >= r->ndesc)
        return false;
    return r->queued > 0u && r->tail != dmaIdx;
}

#endif /* Mwx7925Ring_h */
