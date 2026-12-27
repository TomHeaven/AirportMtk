#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Ring.h"
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Txp.h"

static uint32_t
rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main()
{
    /* Constants and layout offsets. */
    assert(MWX7925_RING_DESC_BYTES == 16u);
    assert(MWX7925_RING_DESC_DWORDS == 4u);
    assert(MWX7925_RING_DESC_BUF0_OFF == 0u);
    assert(MWX7925_RING_DESC_CTRL_OFF == 4u);
    assert(MWX7925_RING_DESC_BUF1_OFF == 8u);
    assert(MWX7925_RING_DESC_INFO_OFF == 12u);
    assert(MWX7925_DMA_CTL_SD_LEN_MASK == 0x3fffu);
    assert(MWX7925_DMA_CTL_SD_LEN1_SHIFT == 0u);
    assert(MWX7925_DMA_CTL_SD_LEN1_MASK == 0x00003fffu);
    assert(MWX7925_DMA_CTL_LAST_SEC1 == 0x00004000u);
    assert(MWX7925_DMA_CTL_BURST == 0x00008000u);
    assert(MWX7925_DMA_CTL_SD_LEN0_SHIFT == 16u);
    assert(MWX7925_DMA_CTL_SD_LEN0_MASK == 0x3fff0000u);
    assert(MWX7925_DMA_CTL_LAST_SEC0 == 0x40000000u);
    assert(MWX7925_DMA_CTL_DMA_DONE == 0x80000000u);
    assert(MWX7925_DMA_LEN_MAX == 0x3fffu);
    assert(MWX7925_TXWI_TXP_SIZE_BYTES == 64u);

    /* Ctrl encode/decode. */
    {
        uint32_t c = mwx7925DmaCtl(0x3fffu, 0x2abcu, true, true, true, true);
        assert(c == 0xffffeabcu);
        assert(mwx7925DmaCtlLen0(c) == 0x3fffu);
        assert(mwx7925DmaCtlLen1(c) == 0x2abcu);
        assert(mwx7925DmaCtlLast0(c));
        assert(mwx7925DmaCtlLast1(c));
        assert(mwx7925DmaCtlBurst(c));
        assert(mwx7925DmaCtlDone(c));
        assert(!mwx7925DmaCtlMore(c));

        uint32_t z = mwx7925DmaCtl(0, 0, false, false, false, false);
        assert(z == 0u);
        assert(mwx7925DmaCtlLen0(z) == 0u && mwx7925DmaCtlLen1(z) == 0u);
        assert(!mwx7925DmaCtlLast0(z) && !mwx7925DmaCtlLast1(z));
        assert(!mwx7925DmaCtlBurst(z) && !mwx7925DmaCtlDone(z));
        assert(mwx7925DmaCtlMore(z));

        /* Lengths are masked to 14 bits. */
        uint32_t m = mwx7925DmaCtl(0x1ffffu, 0xffffu, false, false, false, false);
        assert(mwx7925DmaCtlLen0(m) == 0x3fffu);
        assert(mwx7925DmaCtlLen1(m) == 0x3fffu);
    }

    /* Single-buffer TX descriptor (64B TXWI+TXP buffer). */
    {
        struct Mwx7925RingDesc d;
        memset(&d, 0xaa, sizeof(d));
        assert(mwx7925RingDescTx1(&d, 0x12340000ull, 64u));
        assert(d.buf0 == 0x12340000u);
        assert(d.ctrl == 0x40400000u);  /* len0=64 | LAST_SEC0 */
        assert(d.buf1 == 0u && d.info == 0u);
        assert(mwx7925DmaCtlLen0(d.ctrl) == 64u);
        assert(mwx7925DmaCtlLast0(d.ctrl) && !mwx7925DmaCtlLast1(d.ctrl));
        assert(!mwx7925DmaCtlDone(d.ctrl) && !mwx7925DmaCtlMore(d.ctrl));

        uint8_t raw[16];
        memset(raw, 0xaa, sizeof(raw));
        mwx7925RingDescPack(&d, raw);
        static const uint8_t exp[16] = {
            0x00, 0x00, 0x34, 0x12,
            0x00, 0x00, 0x40, 0x40,
            0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00,
        };
        assert(memcmp(raw, exp, sizeof(exp)) == 0);
        assert(rdLe32(raw + 4) == 0x40400000u);

        struct Mwx7925RingDesc u;
        memset(&u, 0, sizeof(u));
        assert(mwx7925RingDescUnpack(raw, &u));
        assert(u.buf0 == d.buf0 && u.ctrl == d.ctrl &&
               u.buf1 == d.buf1 && u.info == d.info);
        assert(!mwx7925RingDescUnpack(0, &u));
        assert(!mwx7925RingDescUnpack(raw, 0));
        mwx7925RingDescPack(0, raw);
        mwx7925RingDescPack(&d, 0);

        /* Boundaries. */
        assert(mwx7925RingDescTx1(&d, 0xffffffffull, 1u));
        assert(d.buf0 == 0xffffffffu && mwx7925DmaCtlLen0(d.ctrl) == 1u);
        assert(mwx7925RingDescTx1(&d, 0ull, 0x3fffu));
        assert(mwx7925DmaCtlLen0(d.ctrl) == 0x3fffu);

        /* Rejections leave the descriptor untouched. */
        memset(&d, 0x5a, sizeof(d));
        struct Mwx7925RingDesc save = d;
        assert(!mwx7925RingDescTx1(0, 0x1000ull, 64u));
        assert(!mwx7925RingDescTx1(&d, 0x100000000ull, 64u));
        assert(!mwx7925RingDescTx1(&d, 0x1000ull, 0u));
        assert(!mwx7925RingDescTx1(&d, 0x1000ull, 0x4000u));
        assert(memcmp(&d, &save, sizeof(d)) == 0);
    }

    /* Single-buffer RX descriptor: MT7925 omits LAST_SEC0. */
    {
        struct Mwx7925RingDesc d;
        memset(&d, 0xaa, sizeof(d));
        assert(mwx7925RingDescRx(&d, 0xdead0000ull, 2048u));
        assert(d.buf0 == 0xdead0000u);
        assert(d.ctrl == 0x08000000u);  /* len0=2048, no LAST_SEC0 */
        assert(d.buf1 == 0u && d.info == 0u);
        assert(mwx7925DmaCtlLen0(d.ctrl) == 2048u);
        assert(!mwx7925DmaCtlLast0(d.ctrl));
        assert(mwx7925DmaCtlMore(d.ctrl));
        assert(!mwx7925DmaCtlDone(d.ctrl));

        assert(mwx7925RingDescRx(&d, 0x1000ull, 1u));
        assert(mwx7925DmaCtlLen0(d.ctrl) == 1u && !mwx7925DmaCtlLast0(d.ctrl));
        assert(mwx7925RingDescRx(&d, 0x1000ull, 0x3fffu));
        assert(mwx7925DmaCtlLen0(d.ctrl) == 0x3fffu);

        memset(&d, 0x5a, sizeof(d));
        struct Mwx7925RingDesc save = d;
        assert(!mwx7925RingDescRx(0, 0x1000ull, 2048u));
        assert(!mwx7925RingDescRx(&d, 0x100000000ull, 2048u));
        assert(!mwx7925RingDescRx(&d, 0x1000ull, 0u));
        assert(!mwx7925RingDescRx(&d, 0x1000ull, 0x4000u));
        assert(memcmp(&d, &save, sizeof(d)) == 0);
    }

    /* Reset descriptor. */
    {
        struct Mwx7925RingDesc d;
        memset(&d, 0xaa, sizeof(d));
        mwx7925RingDescReset(&d);
        assert(d.buf0 == 0 && d.buf1 == 0 && d.info == 0);
        assert(d.ctrl == 0x80000000u && mwx7925DmaCtlDone(d.ctrl));
        mwx7925RingDescReset(0);
    }

    /* Generic paired-buffer builder. */
    {
        struct Mwx7925RingDesc descs[3];
        struct Mwx7925RingBuf bufs[5];
        uint32_t used = 0;

        /* nbufs=1 -> LAST_SEC0 single. */
        bufs[0] = { 0x00001000ull, 1500u };
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925RingDescBuild(descs, 3, bufs, 1, &used));
        assert(used == 1u);
        assert(descs[0].buf0 == 0x1000u && descs[0].buf1 == 0u &&
               descs[0].info == 0u);
        assert(descs[0].ctrl == (1500u << 16) + 0x40000000u);
        assert(descs[1].buf0 == 0xaaaaaaaau);
        assert(descs[2].ctrl == 0xaaaaaaaau);

        /* nbufs=2 -> LAST_SEC1 on second buffer of one pair. */
        bufs[0] = { 0x00001000ull, 1500u };
        bufs[1] = { 0x00002000ull, 500u };
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925RingDescBuild(descs, 3, bufs, 2, &used));
        assert(used == 1u);
        assert(descs[0].buf0 == 0x1000u && descs[0].buf1 == 0x2000u);
        assert(descs[0].ctrl == 0x05dc41f4u);
        assert(mwx7925DmaCtlLen0(descs[0].ctrl) == 1500u);
        assert(mwx7925DmaCtlLen1(descs[0].ctrl) == 500u);
        assert(mwx7925DmaCtlLast1(descs[0].ctrl));
        assert(!mwx7925DmaCtlLast0(descs[0].ctrl));
        assert(descs[1].buf0 == 0xaaaaaaaau);

        /* nbufs=3 -> 2 descriptors, LAST_SEC0 on trailing single. */
        bufs[0] = { 0x00001000ull, 64u };
        bufs[1] = { 0x00002000ull, 2048u };
        bufs[2] = { 0x00003000ull, 300u };
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925RingDescBuild(descs, 3, bufs, 3, &used));
        assert(used == 2u);
        assert(descs[0].buf0 == 0x1000u && descs[0].buf1 == 0x2000u);
        assert(descs[0].ctrl == 0x00400800u);
        assert(descs[1].buf0 == 0x3000u && descs[1].buf1 == 0u &&
               descs[1].info == 0u);
        assert(descs[1].ctrl == 0x412c0000u);
        assert(descs[2].buf0 == 0xaaaaaaaau);

        /* nbufs=4 -> 2 descriptors, LAST_SEC1 on last pair. */
        bufs[0] = { 0x1000ull, 100u };
        bufs[1] = { 0x2000ull, 200u };
        bufs[2] = { 0x3000ull, 300u };
        bufs[3] = { 0x4000ull, 400u };
        assert(mwx7925RingDescBuild(descs, 3, bufs, 4, &used));
        assert(used == 2u);
        assert(descs[0].ctrl == 0x006400c8u);
        assert(descs[1].buf0 == 0x3000u && descs[1].buf1 == 0x4000u);
        assert(descs[1].ctrl == 0x012c4190u);
        assert(mwx7925DmaCtlLast1(descs[1].ctrl) &&
               !mwx7925DmaCtlLast0(descs[1].ctrl));

        /* nbufs=5 -> 3 descriptors, LAST_SEC0 on final single. */
        bufs[0] = { 0x1000ull, 10u };
        bufs[1] = { 0x2000ull, 20u };
        bufs[2] = { 0x3000ull, 30u };
        bufs[3] = { 0x4000ull, 40u };
        bufs[4] = { 0x5000ull, 50u };
        assert(mwx7925RingDescBuild(descs, 3, bufs, 5, &used));
        assert(used == 3u);
        assert(descs[0].ctrl == 0x000a0014u);
        assert(descs[1].ctrl == 0x001e0028u);
        assert(descs[2].buf0 == 0x5000u && descs[2].buf1 == 0u);
        assert(descs[2].ctrl == 0x40320000u);

        /* Capacity / argument validation, atomic on error. */
        memset(descs, 0xaa, sizeof(descs));
        assert(mwx7925RingDescBuild(descs, 3, bufs, 5, 0)); /* no out arg */
        memset(descs, 0xaa, sizeof(descs));
        used = 99;
        assert(!mwx7925RingDescBuild(0, 3, bufs, 5, &used));
        assert(used == 0u);
        assert(!mwx7925RingDescBuild(descs, 3, 0, 5, &used));
        assert(!mwx7925RingDescBuild(descs, 3, bufs, 0, &used));
        assert(!mwx7925RingDescBuild(descs, 2, bufs, 5, &used));
        assert(used == 0u);
        for (uint32_t i = 0; i < 3; i++)
            assert(descs[i].buf0 == 0xaaaaaaaau);

        struct Mwx7925RingBuf bad[2] = {
            { 0x1000ull, 10u },
            { 0x100000000ull, 20u },
        };
        assert(!mwx7925RingDescBuild(descs, 3, bad, 2, &used));
        assert(used == 0u && descs[0].buf0 == 0xaaaaaaaau);
        bad[1] = { 0x2000ull, 0u };
        assert(!mwx7925RingDescBuild(descs, 3, bad, 2, &used));
        assert(descs[0].buf0 == 0xaaaaaaaau);
        bad[1] = { 0x2000ull, 0x4000u };
        assert(!mwx7925RingDescBuild(descs, 3, bad, 2, &used));
        assert(descs[0].buf0 == 0xaaaaaaaau);
        bad[1] = { 0xffffffffull, 0x3fffu };
        assert(mwx7925RingDescBuild(descs, 3, bad, 2, &used));
        assert(used == 1u && descs[0].buf0 == 0x1000u &&
               descs[0].buf1 == 0xffffffffu);
        assert(mwx7925DmaCtlLen0(descs[0].ctrl) == 10u &&
               mwx7925DmaCtlLen1(descs[0].ctrl) == 0x3fffu);
    }

    /* Ring init / wrap / index / sync. */
    {
        struct Mwx7925RingState r;
        assert(!mwx7925RingInit(0, 8));
        assert(!mwx7925RingInit(&r, 0));
        assert(!mwx7925RingInit(&r, 1));
        assert(!mwx7925RingInit(&r, 0x10000u));
        assert(mwx7925RingInit(&r, 8));
        assert(r.ndesc == 8u && r.head == 0u && r.tail == 0u &&
               r.queued == 0u);
        assert(mwx7925RingInit(&r, 1536)); /* non-power-of-two (RX ring) */
        assert(1536u == r.ndesc);

        assert(mwx7925RingInit(&r, 8));
        assert(mwx7925RingIndex(&r, 6, 4) == 2u);
        assert(mwx7925RingIndex(&r, 7, 1) == 0u);
        assert(mwx7925RingIndex(&r, 7, 8) == 7u);
        assert(mwx7925RingIndex(&r, 0, 0) == 0u);
        assert(mwx7925RingIndex(&r, 8, 1) == 0u);  /* base out of range */
        assert(mwx7925RingIndex(0, 0, 1) == 0u);
        struct Mwx7925RingState z;
        memset(&z, 0, sizeof(z));
        assert(mwx7925RingIndex(&z, 0, 1) == 0u);

        assert(mwx7925RingInit(&r, 1536));
        assert(mwx7925RingIndex(&r, 1534, 3) == 1u);
        assert(mwx7925RingIndex(&r, 1535, 1535) == 1534u);

        assert(mwx7925RingInit(&r, 8));
        r.head = 7;
        r.tail = 5;
        r.queued = 6;
        assert(mwx7925RingSyncFromDma(&r, 5) == 5u);
        assert(r.head == 5u && r.tail == 5u && r.queued == 0u);
        r.head = 7;
        r.tail = 3;
        r.queued = 2;
        assert(mwx7925RingSyncFromDma(&r, 8) == 0u);  /* out of range -> 0 */
        assert(r.head == 0u && r.tail == 0u && r.queued == 0u);
        assert(mwx7925RingSyncFromDma(0, 2) == 0u);
    }

    /* TX ring enqueue semantics (Linux queued + slots < ndesc - 1). */
    {
        struct Mwx7925RingState r;
        uint32_t idx = 0xdeadbeef;
        assert(mwx7925RingInit(&r, 8));
        assert(mwx7925RingTxFreeSlots(&r) == 6u);
        assert(mwx7925RingTxFreeSlots(0) == 0u);
        assert(mwx7925RingCanEnqueueTx(&r, 6) &&
               !mwx7925RingCanEnqueueTx(&r, 7));
        assert(!mwx7925RingCanEnqueueTx(&r, 0));
        assert(!mwx7925RingCanEnqueueTx(0, 1));

        assert(mwx7925RingEnqueueTx(&r, 2, &idx));
        assert(idx == 0u && r.head == 2u && r.tail == 0u && r.queued == 2u);
        assert(mwx7925RingTxFreeSlots(&r) == 4u);
        assert(mwx7925RingEnqueueTx(&r, 4, &idx));
        assert(idx == 2u && r.head == 6u && r.queued == 6u);
        assert(mwx7925RingTxFreeSlots(&r) == 0u);
        assert(!mwx7925RingEnqueueTx(&r, 1, &idx));
        assert(r.head == 6u && r.queued == 6u);
        assert(!mwx7925RingEnqueueTx(&r, 0, &idx));
        assert(!mwx7925RingEnqueueTx(0, 1, &idx));

        /* Consume 1, enqueue 1 -> wraps to slot 7 after head=7. */
        assert(mwx7925RingConsume(&r, 1, &idx));
        assert(idx == 0u && r.tail == 1u && r.queued == 5u);
        assert(mwx7925RingTxFreeSlots(&r) == 1u);
        assert(mwx7925RingEnqueueTx(&r, 1, &idx));
        assert(idx == 6u && r.head == 7u && r.queued == 6u);

        /* Consume 3 (tail 1 -> 4), enqueue 3 (slots 7,0,1). */
        assert(mwx7925RingConsume(&r, 3, &idx));
        assert(idx == 1u && r.tail == 4u && r.queued == 3u);
        assert(mwx7925RingEnqueueTx(&r, 3, &idx));
        assert(idx == 7u && r.head == 2u && r.queued == 6u);
        assert(mwx7925RingIndex(&r, idx, 1) == 0u);
        assert(mwx7925RingIndex(&r, idx, 2) == 1u);

        /* Drain with wrap: tail 4 + 6 -> 2, queued 0. */
        assert(mwx7925RingConsume(&r, 6, &idx));
        assert(idx == 4u && r.tail == 2u && r.queued == 0u);
        assert(r.head == r.tail);
        assert(!mwx7925RingConsume(&r, 1, &idx));
        assert(!mwx7925RingConsume(&r, 0, &idx));
        assert(!mwx7925RingConsume(0, 1, &idx));
        assert(!mwx7925RingConsume(&r, 8, &idx)); /* even if queued 0 */
        assert(r.tail == 2u && r.queued == 0u);

        /* ndesc=3 holds at most 1 descriptor (ndesc-2). */
        assert(mwx7925RingInit(&r, 3));
        assert(mwx7925RingTxFreeSlots(&r) == 1u);
        assert(mwx7925RingEnqueueTx(&r, 1, &idx) && idx == 0u);
        assert(!mwx7925RingEnqueueTx(&r, 1, &idx));
        assert(mwx7925RingConsume(&r, 1, &idx) && idx == 0u);
        assert(mwx7925RingEnqueueTx(&r, 1, &idx) && idx == 1u);
        assert(!mwx7925RingEnqueueTx(&r, 1, &idx));
        assert(mwx7925RingConsume(&r, 1, &idx) && idx == 1u);
        assert(mwx7925RingEnqueueTx(&r, 1, &idx) && idx == 2u);
        assert(r.head == 0u && r.queued == 1u);
        assert(mwx7925RingConsume(&r, 1, &idx) && idx == 2u);
        assert(r.tail == 0u && r.queued == 0u);

        /* ndesc=2 can never enqueue TX descriptors. */
        assert(mwx7925RingInit(&r, 2));
        assert(mwx7925RingTxFreeSlots(&r) == 0u);
        assert(!mwx7925RingEnqueueTx(&r, 1, &idx));
    }

    /* RX fill semantics (queued < ndesc - 1). */
    {
        struct Mwx7925RingState r;
        uint32_t idx = 0;
        assert(mwx7925RingInit(&r, 8));
        assert(mwx7925RingRxFreeSlots(&r) == 7u);
        assert(mwx7925RingRxFreeSlots(0) == 0u);
        assert(!mwx7925RingEnqueueRx(&r, 0, &idx));
        assert(!mwx7925RingEnqueueRx(&r, 8, &idx));
        assert(!mwx7925RingEnqueueRx(0, 1, &idx));
        assert(mwx7925RingEnqueueRx(&r, 4, &idx));
        assert(idx == 0u && r.head == 4u && r.queued == 4u);
        assert(mwx7925RingRxFreeSlots(&r) == 3u);
        assert(!mwx7925RingEnqueueRx(&r, 4, &idx));
        assert(mwx7925RingEnqueueRx(&r, 3, &idx));
        assert(idx == 4u && r.head == 7u && r.queued == 7u);
        assert(mwx7925RingRxFreeSlots(&r) == 0u);
        assert(!mwx7925RingEnqueueRx(&r, 1, &idx));

        assert(mwx7925RingConsume(&r, 2, &idx));
        assert(idx == 0u && r.tail == 2u && r.queued == 5u);
        assert(mwx7925RingRxFreeSlots(&r) == 2u);
        assert(mwx7925RingEnqueueRx(&r, 2, &idx));
        assert(idx == 7u && r.head == 1u && r.queued == 7u);
        assert(mwx7925RingIndex(&r, idx, 1) == 0u);
        assert(mwx7925RingConsume(&r, 7, &idx));
        assert(idx == 2u && r.tail == 1u && r.queued == 0u);

        /* ndesc=2 holds exactly one RX buffer and wraps. */
        assert(mwx7925RingInit(&r, 2));
        assert(mwx7925RingRxFreeSlots(&r) == 1u);
        assert(mwx7925RingEnqueueRx(&r, 1, &idx) && idx == 0u);
        assert(mwx7925RingRxFreeSlots(&r) == 0u);
        assert(!mwx7925RingEnqueueRx(&r, 1, &idx));
        assert(mwx7925RingConsume(&r, 1, &idx) && idx == 0u);
        assert(mwx7925RingEnqueueRx(&r, 1, &idx) && idx == 1u);
        assert(r.head == 0u && r.tail == 1u && r.queued == 1u);
    }

    /* DMA pending gating (tail != dma_idx, valid index, buffers queued). */
    {
        struct Mwx7925RingState r;
        uint32_t idx;
        assert(mwx7925RingInit(&r, 8));
        assert(!mwx7925RingDmaPending(&r, 0));   /* queued == 0 */
        assert(mwx7925RingEnqueueRx(&r, 4, &idx));
        assert(!mwx7925RingDmaPending(&r, 0));   /* tail == dma_idx */
        /* queued>0 and tail(0) != dmaIdx(4) -> pending per Linux loop
         * (dma_idx 4 means the device advanced past slots 0..3) */
        assert(mwx7925RingDmaPending(&r, 2));
        assert(mwx7925RingDmaPending(&r, 4));
        assert(!mwx7925RingDmaPending(&r, 8));
        assert(!mwx7925RingDmaPending(&r, 0xffffffffu));
        assert(!mwx7925RingDmaPending(0, 0));
        assert(mwx7925RingConsume(&r, 4, &idx));
        assert(!mwx7925RingDmaPending(&r, 2));   /* queued == 0 */
    }

    /* Integration: 64B TXWI+TXP buffer descriptor into ring slot 0. */
    {
        uint8_t frame[64];
        memset(frame, 0, sizeof(frame));
        struct Mwx7925TxwiParams p;
        memset(&p, 0, sizeof(p));
        p.frame.data = frame;
        p.frame.len = 100;
        p.frame.fc = 0x0088;
        p.frame.hdrLen = 26;
        p.frame.tid = 5;
        p.wlanIdx = 0x123;
        p.isMmio = true;
        struct Mwx7925Txwi txwi;
        assert(mwx7925TxwiBuild(&p, &txwi));
        struct Mwx7925TxpSeg seg = { 0x22220000ull, 1500u };
        uint8_t buf64[64];
        assert(mwx7925TxwiTxpPack(&txwi, 0x4567u, &seg, 1, buf64));

        struct Mwx7925RingState r;
        assert(mwx7925RingInit(&r, 128));
        uint32_t first = 0;
        assert(mwx7925RingEnqueueTx(&r, 1, &first) && first == 0u);

        struct Mwx7925RingDesc d;
        assert(mwx7925RingDescTx1(&d, 0x00400000ull, 64u));
        uint8_t slot[16];
        mwx7925RingDescPack(&d, slot);
        struct Mwx7925RingDesc rd;
        assert(mwx7925RingDescUnpack(slot, &rd));
        assert(rd.buf0 == 0x00400000u);
        assert(mwx7925DmaCtlLen0(rd.ctrl) == 64u &&
               mwx7925DmaCtlLast0(rd.ctrl));
        assert(rd.buf1 == 0u && rd.info == 0u);
        uint32_t doneIdx = 7;
        assert(mwx7925RingConsume(&r, 1, &doneIdx) && doneIdx == 0u);
        assert(r.head == 1u && r.tail == 1u && r.queued == 0u);
    }

    printf("MWX_7925_RING_TEST_OK\n");
    return 0;
}
