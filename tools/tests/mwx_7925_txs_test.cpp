#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Txs.h"

int main()
{
    assert(MWX7925_TXS_HDR_DWORDS == 4u);
    assert(MWX7925_TXS_RECORD_DWORDS == 12u);
    assert(MWX7925_TXS_RECORD_BYTES == 48u);
    assert(MWX7925_TXS_USED_DWORDS == 8u);
    assert(MWX7925_TXS_USED_BYTES == 32u);
    assert(MWX7925_TXS_MCU_HDR_DWORDS == 2u);
    assert(MWX7925_TXS_MCU_RECORD_DWORDS == 8u);
    assert(MWX7925_TXS_MCU_RECORD_BYTES == 32u);
    assert(MWX7925_TXS0_ACK_ERROR_MASK == 0x00070000u);
    assert(MWX7925_TXS1_SEQNO_MASK == 0xfff00000u &&
           MWX7925_TXS2_WCID_MASK == 0x0fff0000u &&
           MWX7925_TXS3_PID_MASK == 0xff000000u);

    uint8_t rec[48];
    memset(rec, 0xee, sizeof(rec));
    uint32_t t0 = (2u << 29) | (3u << 26) | (1u << 25) | (1u << 23) |
                  (1u << 22) | (1u << 21) | (1u << 20) | (1u << 19) |
                  (1u << 17) | (1u << 15) | (1u << 14) | 0x2abcu;
    uint32_t t1 = (0xabcu << 20) | (5u << 16) | (0x7eu << 8) | 0x2au;
    uint32_t t2 = (2u << 30) | (1u << 28) | (0x456u << 16) | 0x1234u;
    uint32_t t3 = (0x37u << 24) | (1u << 7) | (1u << 6) | (2u << 4) |
                  (1u << 3) | 5u;
    mwx7925PutLe32(rec + 0, t0);
    mwx7925PutLe32(rec + 4, t1);
    mwx7925PutLe32(rec + 8, t2);
    mwx7925PutLe32(rec + 12, t3);
    mwx7925PutLe32(rec + 16, 0x12345678u);
    mwx7925PutLe32(rec + 20, 0xaabbccddu);
    mwx7925PutLe32(rec + 24, 0x11223344u);
    mwx7925PutLe32(rec + 28, 0x55667788u);
    for (uint32_t i = 0; i < 4; i++)
        mwx7925PutLe32(rec + 32 + i * 4, 0xdead0000u + i);

    struct Mwx7925TxsInfo ti;
    memset(&ti, 0, sizeof(ti));
    assert(!mwx7925ParseTxs(rec, 31, &ti));
    assert(!mwx7925ParseTxs(0, 48, &ti));
    assert(!mwx7925ParseTxs(rec, 48, 0));
    assert(mwx7925ParseTxs(rec, 32, &ti));
    assert(mwx7925ParseTxs(rec, 48, &ti));
    assert(ti.bw == 2 && ti.tid == 3 && ti.ampdu == 1 && ti.format == 1);
    assert(ti.baError == 1 && ti.psFlag == 1 && ti.txopTimeout == 1 &&
           ti.bipError == 1 && ti.queueTimeout == 0 && ti.rtsTimeout == 1 &&
           ti.ackTimeout == 0 && ti.ackError == 1);
    assert(ti.statusHost == 1 && ti.statusMcu == 1 && ti.txRate == 0x2abcu);
    assert(ti.seqNo == 0xabc && ti.respRate == 5 && ti.rxvSeqNo == 0x7e &&
           ti.txPowerDbm == 0x2a);
    assert(ti.bfStatus == 2 && ti.band == 1 && ti.wcid == 0x456 &&
           ti.txDelay == 0x1234);
    assert(ti.pid == 0x37 && ti.rateStbc == 1 && ti.fixedRate == 1 &&
           ti.src == 2 && ti.sharedAntenna == 1 && ti.lastTxRate == 5);
    assert(ti.timestamp == 0x12345678u);
    assert(ti.txs5 == 0xaabbccddu && ti.txs6 == 0x11223344u &&
           ti.txs7 == 0x55667788u);
    assert(ti.raw[0] == t0 && ti.raw[1] == t1 && ti.raw[2] == t2 &&
           ti.raw[3] == t3 && ti.raw[4] == 0x12345678u);
    assert(!mwx7925TxsFormatIsPpdu(0) && !mwx7925TxsFormatIsPpdu(1) &&
           mwx7925TxsFormatIsPpdu(2) && mwx7925TxsFormatIsPpdu(3));
    assert(mwx7925TxsHasAckError(t0));
    assert(!mwx7925TxsHasAckError(1u << 20));
    assert(mwx7925TxsHasAckError(1u << 18) && mwx7925TxsHasAckError(1u << 17) &&
           mwx7925TxsHasAckError(1u << 16));

    // MPDU F0 decoder.
    struct Mwx7925TxsMpduF0 f0;
    memset(&f0, 0, sizeof(f0));
    mwx7925TxsDecodeMpduF0((1u << 31) | (1u << 30) | (0x1fu << 25) |
                            0x01abcdefu, 0x04030201u, 0x80706050u, &f0);
    assert(f0.finalMpdu == 1 && f0.qos == 1 && f0.txCount == 0x1f);
    assert(f0.frontTime == 0x01abcdefu);
    assert(f0.noise[0] == 1 && f0.noise[1] == 2 && f0.noise[2] == 3 &&
           f0.noise[3] == 4);
    assert(f0.rcpi[0] == 0x50 && f0.rcpi[1] == 0x60 &&
           f0.rcpi[2] == 0x70 && f0.rcpi[3] == 0x80);

    // MPDU F1 decoder.
    struct Mwx7925TxsMpduF1 f1;
    memset(&f1, 0, sizeof(f1));
    mwx7925TxsDecodeMpduF1((0x12u << 24) | 0xabcdefu,
                           (0x34u << 24) | 0x123456u,
                           (0x56u << 24) | 0x789abcu, &f1);
    assert(f1.txCount == 0x12 && f1.txBytes == 0xabcdefu);
    assert(f1.failCount == 0x34 && f1.failBytes == 0x123456u);
    assert(f1.retryCount == 0x56 && f1.retryBytes == 0x789abcu);

    // PPDU decoder.
    struct Mwx7925TxsPpduStats ps;
    memset(&ps, 0, sizeof(ps));
    mwx7925TxsDecodePpdu((0x5au << 20) | (1u << 15) | 0x1234u,
                         (0x05u << 20) | 0x0567u,
                         (0x0au << 20) | (1u << 15) | 0x0789u, &ps);
    assert(ps.txCount == 0x5a && ps.txByteScale == 1 && ps.txBytes == 0x1234);
    assert(ps.failCount == 5 && ps.failByteScale == 0 &&
           ps.failBytes == 0x0567);
    assert(ps.retryCount == 0x0a && ps.retryByteScale == 1 &&
           ps.retryBytes == 0x0789);
    // Null decoder outputs are ignored.
    mwx7925TxsDecodeMpduF0(0, 0, 0, 0);
    mwx7925TxsDecodeMpduF1(0, 0, 0, 0);
    mwx7925TxsDecodePpdu(0, 0, 0, 0);

    printf("MWX_7925_TXS_TEST_OK\n");
    return 0;
}
