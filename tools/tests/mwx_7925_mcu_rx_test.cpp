#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925McuRx.h"

static void
initRxd(uint8_t *buf, uint32_t len, uint8_t eid, uint8_t seq, uint8_t option,
        uint8_t extEid)
{
    memset(buf, 0, len);
    buf[36] = eid;
    buf[37] = seq;
    buf[38] = option;
    buf[40] = extEid;
}

static void
putLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

int main()
{
    assert(MWX7925_MCU_STATUS_WLAN_FAILURE == 0xc0000001u);
    assert(MWX7925_MCU_RX_MIN_ROUTE_BYTES == 41u);
    assert(MWX7925_MCU_RX_PATCH_OFFSET == 40u);
    assert(MWX7925_MCU_RX_UNI_EVENT_BYTES == 8u);
    assert(MWX7925_MCU_RX_PENDING_MAX == 8u);
    assert(MWX7925_MCU_CMD_CB_PATCH_SEM_CONTROL == 0x30u);
    assert(MWX7925_MCU_CMD_CB_PATCH_FINISH_REQ == 0x32u);
    assert(MWX7925_MCU_UNI_CMD_NAN == (0x20000u | 0x56u));

    /* Status mapping. */
    assert(mwx7925McuStatusErr(0u) == MWX7925_MCU_RX_OK);
    assert(mwx7925McuStatusErr(0xc0000001u) == MWX7925_MCU_RX_ENOLINK);
    assert(mwx7925McuStatusErr(1u) == MWX7925_MCU_RX_EREMOTEIO);
    assert(mwx7925McuStatusErr(0xffffffffu) == MWX7925_MCU_RX_EREMOTEIO);

    /* RX frame classification / routing. */
    {
        uint8_t rx[64];
        struct Mwx7925McuRxFrameInfo fi;

        initRxd(rx, 44, 0x01, 5, 0x00, 0x99);
        assert(mwx7925McuRxClassify(rx, 44, &fi));
        assert(fi.route == MWX7925_MCU_RX_ROUTE_RESPONSE);
        assert(!fi.unsolicited && fi.isResult);
        assert(fi.eid == 0x01u && fi.seq == 5u && fi.option == 0u &&
               fi.extEid == 0x99u);
        assert(fi.hasPayload && fi.payloadOffset == 44u &&
               fi.payloadLen == 0u);

        /* Unsolicited event (BIT(2)) regardless of eid. */
        initRxd(rx, 44, 0x0e, 3, 0x04, 0x77);
        assert(mwx7925McuRxClassify(rx, 44, &fi));
        assert(fi.route == MWX7925_MCU_RX_ROUTE_UNSOLICITED);
        assert(fi.unsolicited && !fi.isResult);
        assert(fi.eid == 0x0e && fi.seq == 3 && fi.extEid == 0x77);
        assert(fi.hasPayload && fi.payloadOffset == 44u);
        rx[38] = 0x06;
        assert(mwx7925McuRxClassify(rx, 44, &fi) && fi.unsolicited);
        rx[38] = 0x02;  /* EVENT bit only is not unsolicited */
        assert(mwx7925McuRxClassify(rx, 44, &fi) && !fi.unsolicited);
        assert(fi.route == MWX7925_MCU_RX_ROUTE_RESPONSE);

        /* 41..43 bytes: routable, but no post-RXD payload. */
        initRxd(rx, 43, 0x01, 2, 0, 0x11);
        assert(mwx7925McuRxClassify(rx, 41, &fi));
        assert(fi.route == MWX7925_MCU_RX_ROUTE_RESPONSE);
        assert(!fi.hasPayload && fi.payloadOffset == 0u &&
               fi.payloadLen == 0u);
        assert(mwx7925McuRxClassify(rx, 43, &fi) && !fi.hasPayload);
        assert(!mwx7925McuRxClassify(rx, 40, &fi));
        assert(fi.route == MWX7925_MCU_RX_ROUTE_DROP);
        assert(!mwx7925McuRxClassify(0, 44, &fi));
        assert(!mwx7925McuRxClassify(rx, 44, 0));

        /* Payload after the 44-byte RXD. */
        memset(rx, 0, sizeof(rx));
        initRxd(rx, 50, 0x01, 7, 0, 0x22);
        for (uint32_t i = 0; i < 6; i++)
            rx[44 + i] = (uint8_t)(0x80 + i);
        assert(mwx7925McuRxClassify(rx, 50, &fi));
        assert(fi.hasPayload && fi.payloadOffset == 44u &&
               fi.payloadLen == 6u);
    }

    /* Response parser. */
    {
        uint8_t rx[64];
        struct Mwx7925McuRxOutcome out;
        const uint32_t cmdScan = MWX7925_MCU_UNI_CMD_SCAN_REQ;

        /* Null buffer -> timeout. */
        memset(&out, 0xaa, sizeof(out));
        assert(mwx7925McuParseResponse(cmdScan, 5, 0, 0, false, &out) ==
               MWX7925_MCU_RX_ETIMEDOUT);
        assert(out.result == MWX7925_MCU_RX_ETIMEDOUT && out.seq == 5u);
        assert(mwx7925McuParseResponse(cmdScan, 5, 0, 0, false, 0) ==
               MWX7925_MCU_RX_ETIMEDOUT);

        /* Non-patch needs 44 bytes. */
        initRxd(rx, 44, 0x01, 5, 0, 0x33);
        assert(mwx7925McuParseResponse(cmdScan, 5, rx, 43, false, &out) ==
               MWX7925_MCU_RX_EINVAL);
        assert(out.result == MWX7925_MCU_RX_EINVAL);
        assert(mwx7925McuParseResponse(cmdScan, 5, rx, 44, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.result == MWX7925_MCU_RX_OK);
        assert(out.seq == 5u && out.eid == 0x01u && out.isResult);
        assert(out.payloadOffset == 44u && out.payloadLen == 0u);
        assert(!out.hasPatchRet && !out.hasUniStatus);
        assert(mwx7925McuParseResponse(cmdScan, 5, rx, 44, false, 0) ==
               MWX7925_MCU_RX_OK);

        /* seq mismatch -> EAGAIN. */
        assert(mwx7925McuParseResponse(cmdScan, 6, rx, 44, false, &out) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(out.result == MWX7925_MCU_RX_EAGAIN && out.seq == 5u);

        /* Generic payload after RXD. */
        memset(rx, 0, sizeof(rx));
        initRxd(rx, 52, 0x01, 5, 0, 0x33);
        for (uint32_t i = 0; i < 8; i++)
            rx[44 + i] = (uint8_t)(0x40 + i);
        assert(mwx7925McuParseResponse(cmdScan, 5, rx, 52, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.payloadOffset == 44u && out.payloadLen == 8u);

        /* Patch sem/finish: min 41 bytes, result byte at offset 40. */
        const uint32_t cmdSem =
            MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL);
        initRxd(rx, 45, 0x01, 9, 0, 0x10);
        rx[40] = 0x00;
        assert(mwx7925McuParseResponse(cmdSem, 9, rx, 40, false, &out) ==
               MWX7925_MCU_RX_EINVAL);
        assert(out.result == MWX7925_MCU_RX_EINVAL);
        assert(mwx7925McuParseResponse(cmdSem, 9, rx, 41, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.hasPatchRet && out.patchRet == 0x00u);
        assert(out.payloadOffset == 40u && out.payloadLen == 1u);
        rx[40] = 0x01;
        assert(mwx7925McuParseResponse(cmdSem, 9, rx, 41, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.hasPatchRet && out.patchRet == 0x01u);
        rx[40] = 0x07;
        assert(mwx7925McuParseResponse(cmdSem, 9, rx, 45, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.patchRet == 0x07u && out.payloadOffset == 40u &&
               out.payloadLen == 5u);
        assert(mwx7925McuParseResponse(cmdSem, 10, rx, 45, false, &out) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(out.result == MWX7925_MCU_RX_EAGAIN);

        const uint32_t cmdFinish =
            MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_FINISH_REQ);
        rx[40] = 0x22;
        assert(mwx7925McuParseResponse(cmdFinish, 9, rx, 41, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.hasPatchRet && out.patchRet == 0x22u);

        /* CB patch on MT7925 rejects seq mismatch; MT7928 allows it. */
        const uint32_t cmdCbSem = MWX7925_MCU_CMD_CB_PATCH_SEM_CONTROL;
        const uint32_t cmdCbFinish = MWX7925_MCU_CMD_CB_PATCH_FINISH_REQ;
        initRxd(rx, 41, 0x01, 6, 0, 0x10);
        rx[40] = 0x44;
        assert(mwx7925McuParseResponse(cmdCbSem, 5, rx, 41, false, &out) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(mwx7925McuParseResponse(cmdCbSem, 5, rx, 41, true, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.hasPatchRet && out.patchRet == 0x44u);
        rx[40] = 0x55;
        assert(mwx7925McuParseResponse(cmdCbFinish, 5, rx, 41, true, &out) ==
               MWX7925_MCU_RX_OK);
        assert(out.patchRet == 0x55u);
        assert(mwx7925McuParseResponse(cmdFinish, 5, rx, 41, true, &out) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(mwx7925McuParseResponse(cmdScan, 5, rx, 44, true, &out) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(mwx7925McuParseResponse(cmdSem, 6, rx, 45, true, &out) ==
               MWX7925_MCU_RX_OK);
    }

    /* UNI status commands: 8-byte uni_event after RXD, cid check, status. */
    {
        struct {
            uint32_t cmd;
            uint8_t cid;
        } cases[] = {
            { MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE, 0x01u },
            { MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE, 0x02u },
            { MWX7925_MCU_UNI_CMD_STA_REC_UPDATE, 0x03u },
            { MWX7925_MCU_UNI_CMD_OFFLOAD, 0x06u },
            { MWX7925_MCU_UNI_CMD_SUSPEND, 0x05u },
            { MWX7925_MCU_UNI_CMD_NAN, 0x56u },
        };
        uint8_t rx[64];
        struct Mwx7925McuRxOutcome out;

        for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uint32_t cmd = cases[i].cmd;
            uint8_t cid = cases[i].cid;
            assert((cmd & MWX7925_MCU_CMD_ID_MASK) == cid);

            initRxd(rx, 52, 0x01, 7, 0, 0x01);
            rx[44] = cid;
            putLe32(rx + 48, 0u);
            assert(mwx7925McuParseResponse(cmd, 7, rx, 51, false, &out) ==
                   MWX7925_MCU_RX_EINVAL);
            assert(mwx7925McuParseResponse(cmd, 7, rx, 52, false, &out) ==
                   MWX7925_MCU_RX_OK);
            assert(out.result == MWX7925_MCU_RX_OK);
            assert(out.hasUniStatus && out.uniCid == cid &&
                   out.uniStatus == 0u);
            assert(out.payloadOffset == 44u && out.payloadLen == 8u);

            /* cid mismatch -> EAGAIN. */
            rx[44] = (uint8_t)(cid ^ 0x01u);
            assert(mwx7925McuParseResponse(cmd, 7, rx, 52, false, &out) ==
                   MWX7925_MCU_RX_EAGAIN);
            assert(out.result == MWX7925_MCU_RX_EAGAIN);
            assert(out.hasUniStatus && out.uniCid == (uint8_t)(cid ^ 0x01u));

            /* wlan_failure and other status errors. */
            rx[44] = cid;
            putLe32(rx + 48, 0xc0000001u);
            assert(mwx7925McuParseResponse(cmd, 7, rx, 52, false, &out) ==
                   MWX7925_MCU_RX_ENOLINK);
            assert(out.result == MWX7925_MCU_RX_ENOLINK &&
                   out.uniStatus == 0xc0000001u);
            putLe32(rx + 48, 0x00001234u);
            assert(mwx7925McuParseResponse(cmd, 7, rx, 52, false, &out) ==
                   MWX7925_MCU_RX_EREMOTEIO);
            assert(out.result == MWX7925_MCU_RX_EREMOTEIO &&
                   out.uniStatus == 0x00001234u);

            /* seq mismatch precedes status parsing. */
            putLe32(rx + 48, 0u);
            assert(mwx7925McuParseResponse(cmd, 8, rx, 52, false, &out) ==
                   MWX7925_MCU_RX_EAGAIN);
            assert(!out.hasUniStatus);
        }

        /* Non-status UNI command does not require the 8-byte uni_event. */
        const uint32_t cmdScan = MWX7925_MCU_UNI_CMD_SCAN_REQ;
        initRxd(rx, 44, 0x01, 4, 0, 0x01);
        assert(mwx7925McuParseResponse(cmdScan, 4, rx, 44, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(!out.hasUniStatus && out.payloadLen == 0u);
        memset(rx + 44, 0xff, 8);
        assert(mwx7925McuParseResponse(cmdScan, 4, rx, 52, false, &out) ==
               MWX7925_MCU_RX_OK);
        assert(!out.hasUniStatus && out.payloadOffset == 44u &&
               out.payloadLen == 8u);
    }

    /* TLV iterator. */
    {
        uint8_t buf[32];
        struct Mwx7925McuTlvIter it;
        struct Mwx7925TlvView v;

        /* tag2 len8(4B data), tag3 len4(empty), tag0x10 len12(8B data). */
        static const uint8_t tlvStream[24] = {
            0x02, 0x00, 0x08, 0x00, 0xde, 0xad, 0xbe, 0xef,
            0x03, 0x00, 0x04, 0x00,
            0x10, 0x00, 0x0c, 0x00, 0x01, 0x02, 0x03, 0x04,
            0x05, 0x06, 0x07, 0x08,
        };
        mwx7925McuTlvIterInit(&it, tlvStream, sizeof(tlvStream));
        assert(!it.error && it.offset == 0u);
        assert(mwx7925McuTlvIterNext(&it, &v));
        assert(v.tag == 0x0002u && v.len == 8u && v.dataLen == 4u);
        assert(v.data == tlvStream + 4 && v.data[0] == 0xde &&
               v.data[3] == 0xef);
        assert(mwx7925McuTlvIterNext(&it, &v));
        assert(v.tag == 0x0003u && v.len == 4u && v.dataLen == 0u);
        assert(mwx7925McuTlvIterNext(&it, &v));
        assert(v.tag == 0x0010u && v.len == 12u && v.dataLen == 8u);
        assert(v.data[0] == 0x01 && v.data[7] == 0x08);
        assert(it.offset == 24u);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        assert(!it.error);

        /* Truncated trailing bytes (3 < 4) -> error, stop. */
        memcpy(buf, tlvStream, 8);
        buf[8] = 0xaa;
        buf[9] = 0xbb;
        buf[10] = 0xcc;
        mwx7925McuTlvIterInit(&it, buf, 11);
        assert(mwx7925McuTlvIterNext(&it, &v) && v.tag == 0x0002u);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        assert(it.error && it.offset == 8u);
        assert(!mwx7925McuTlvIterNext(&it, &v));

        /* len < 4 is malformed. */
        buf[0] = 0x02; buf[1] = 0x00; buf[2] = 0x02; buf[3] = 0x00;
        mwx7925McuTlvIterInit(&it, buf, 4);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        assert(it.error);

        /* TLV extends past remaining bytes. */
        buf[0] = 0x02; buf[1] = 0x00; buf[2] = 0x08; buf[3] = 0x00;
        mwx7925McuTlvIterInit(&it, buf, 6);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        assert(it.error);

        /* Empty buffer and null cases. */
        mwx7925McuTlvIterInit(&it, buf, 0);
        assert(!mwx7925McuTlvIterNext(&it, &v) && !it.error);
        mwx7925McuTlvIterInit(&it, 0, 4);
        assert(it.error);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        mwx7925McuTlvIterInit(0, buf, 4);
        assert(!mwx7925McuTlvIterNext(&it, &v));
        mwx7925McuTlvIterInit(&it, buf, 4);
        assert(!mwx7925McuTlvIterNext(&it, 0));
        assert(!mwx7925McuTlvIterNext(0, &v));
    }

    /* Pending table management. */
    {
        struct Mwx7925McuRxTable t;
        struct Mwx7925McuPending pend;
        struct Mwx7925McuRxOutcome out;
        uint32_t slot = 0xdeadbeef;

        memset(&t, 0xaa, sizeof(t));
        mwx7925McuRxTableInit(&t);
        assert(mwx7925McuRxPendingCount(&t) == 0u);
        assert(!mwx7925McuRxPendingFind(&t, 1, &pend, &slot));
        assert(!mwx7925McuRxPendingAdd(0, 0x10, 1, &slot));
        assert(!mwx7925McuRxPendingAdd(&t, 0x10, 0, &slot));
        assert(!mwx7925McuRxPendingAdd(&t, 0x10, 16, &slot));

        assert(mwx7925McuRxPendingAdd(&t, 0x20016, 15, &slot));
        assert(slot == 0u);
        assert(mwx7925McuRxPendingCount(&t) == 1u);
        assert(!mwx7925McuRxPendingAdd(&t, 0x20016, 15, &slot));
        assert(mwx7925McuRxPendingAdd(&t, 0x20002, 8, &slot));
        assert(slot == 1u);
        assert(mwx7925McuRxPendingCount(&t) == 2u);

        assert(mwx7925McuRxPendingFind(&t, 15, &pend, &slot));
        assert(pend.busy && pend.waitResp && pend.cmd == 0x20016u &&
               pend.seq == 15u && slot == 0u);
        assert(mwx7925McuRxPendingFind(&t, 8, 0, &slot) && slot == 1u);
        assert(mwx7925McuRxPendingFind(&t, 8, &pend, 0) &&
               pend.cmd == 0x20002u);
        assert(!mwx7925McuRxPendingFind(&t, 3, &pend, &slot));
        assert(!mwx7925McuRxPendingFind(0, 8, &pend, &slot));

        /* Fill all eight slots. */
        for (uint8_t seq = 1; seq <= 6; seq++)
            assert(mwx7925McuRxPendingAdd(&t, 0x10u + seq, seq, &slot));
        assert(mwx7925McuRxPendingCount(&t) == 8u);
        assert(!mwx7925McuRxPendingAdd(&t, 0x99, 7, &slot));
        assert(mwx7925McuRxPendingCount(&t) == 8u);

        /* Cancel frees a slot for reuse. */
        assert(mwx7925McuRxPendingCancel(&t, 3));
        assert(mwx7925McuRxPendingCount(&t) == 7u);
        assert(!mwx7925McuRxPendingCancel(&t, 3));
        assert(!mwx7925McuRxPendingCancel(&t, 0));
        assert(!mwx7925McuRxPendingCancel(0, 1));
        assert(mwx7925McuRxPendingAdd(&t, 0x77, 7, &slot));
        assert(slot == 4u && mwx7925McuRxPendingCount(&t) == 8u);
        assert(mwx7925McuRxPendingCancelAll(&t) == 8u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);
        assert(mwx7925McuRxPendingCancelAll(&t) == 0u);
        assert(mwx7925McuRxPendingCancelAll(0) == 0u);
        assert(mwx7925McuRxPendingCount(0) == 0u);
        assert(!mwx7925McuRxPendingFind(&t, 7, &pend, &slot));

        /* Timeout removes the slot and reports ETIMEDOUT. */
        assert(mwx7925McuRxPendingAdd(&t, 0x20016, 4, &slot));
        memset(&out, 0xaa, sizeof(out));
        assert(mwx7925McuRxTimeout(&t, 4, &out) == MWX7925_MCU_RX_ETIMEDOUT);
        assert(out.result == MWX7925_MCU_RX_ETIMEDOUT && out.seq == 4u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);
        assert(mwx7925McuRxPendingAdd(&t, 0x20016, 4, &slot));
        assert(mwx7925McuRxTimeout(&t, 4, 0) == MWX7925_MCU_RX_ETIMEDOUT);
        assert(mwx7925McuRxPendingCount(&t) == 0u);
        assert(mwx7925McuRxTimeout(0, 4, 0) == MWX7925_MCU_RX_ETIMEDOUT);
    }

    /* Dispatch: routing + pending matching + slot lifecycle. */
    {
        struct Mwx7925McuRxTable t;
        struct Mwx7925McuRxDispatchResult d;
        uint8_t rx[64];
        uint32_t slot = 0;
        const uint32_t cmdScan = MWX7925_MCU_UNI_CMD_SCAN_REQ;
        const uint32_t cmdDevInfo =
            MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE;
        const uint32_t cmdBss = MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE;
        const uint32_t cmdPatch =
            MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL);

        mwx7925McuRxTableInit(&t);

        /* Generic response consumes matching slot. */
        assert(mwx7925McuRxPendingAdd(&t, cmdScan, 5, &slot));
        initRxd(rx, 52, 0x01, 5, 0, 0x01);
        for (uint32_t i = 0; i < 8; i++)
            rx[44 + i] = (uint8_t)(0x90 + i);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(d.result == MWX7925_MCU_RX_OK);
        assert(d.matched && d.slotIdx == 0u && d.cmd == cmdScan);
        assert(d.frame.route == MWX7925_MCU_RX_ROUTE_RESPONSE &&
               d.frame.seq == 5u && d.frame.isResult);
        assert(d.response.result == MWX7925_MCU_RX_OK &&
               d.response.payloadOffset == 44u &&
               d.response.payloadLen == 8u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);

        /* Same frame again: no pending slot -> EAGAIN. */
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(d.result == MWX7925_MCU_RX_EAGAIN && !d.matched);
        assert(d.frame.route == MWX7925_MCU_RX_ROUTE_RESPONSE &&
               d.frame.seq == 5u);

        /* Unsolicited event never consumes a pending slot (even same seq). */
        assert(mwx7925McuRxPendingAdd(&t, cmdScan, 5, &slot));
        initRxd(rx, 52, 0x0e, 5, 0x04, 0x00);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(d.result == MWX7925_MCU_RX_OK && !d.matched);
        assert(d.frame.route == MWX7925_MCU_RX_ROUTE_UNSOLICITED &&
               d.frame.unsolicited && d.frame.eid == 0x0e &&
               d.frame.seq == 5u);
        assert(mwx7925McuRxPendingCount(&t) == 1u);
        mwx7925McuRxPendingCancelAll(&t);

        /* UNI status success path. */
        assert(mwx7925McuRxPendingAdd(&t, cmdDevInfo, 7, &slot));
        initRxd(rx, 52, 0x01, 7, 0, 0x01);
        rx[44] = 0x01;
        putLe32(rx + 48, 0u);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(d.matched && d.cmd == cmdDevInfo && d.slotIdx == 0u);
        assert(d.response.hasUniStatus && d.response.uniCid == 0x01u &&
               d.response.uniStatus == 0u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);

        /* UNI cid mismatch: EAGAIN keeps the slot; next good frame matches. */
        assert(mwx7925McuRxPendingAdd(&t, cmdBss, 7, &slot));
        initRxd(rx, 52, 0x01, 7, 0, 0x01);
        rx[44] = 0x03;
        putLe32(rx + 48, 0u);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(d.matched && d.cmd == cmdBss && d.result == MWX7925_MCU_RX_EAGAIN);
        assert(d.response.hasUniStatus && d.response.uniCid == 0x03u);
        assert(mwx7925McuRxPendingCount(&t) == 1u);
        rx[44] = 0x02;
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(d.matched && d.cmd == cmdBss);
        assert(mwx7925McuRxPendingCount(&t) == 0u);

        /* Status error removes the slot. */
        assert(mwx7925McuRxPendingAdd(&t, cmdBss, 8, &slot));
        initRxd(rx, 52, 0x01, 8, 0, 0x01);
        rx[44] = 0x02;
        putLe32(rx + 48, 0xc0000001u);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_ENOLINK);
        assert(d.matched && d.response.result == MWX7925_MCU_RX_ENOLINK &&
               d.response.uniStatus == 0xc0000001u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);
        assert(mwx7925McuRxPendingAdd(&t, cmdBss, 8, &slot));
        putLe32(rx + 48, 0x5u);
        assert(mwx7925McuRxDispatch(&t, rx, 52, false, &d) ==
               MWX7925_MCU_RX_EREMOTEIO);
        assert(d.matched && mwx7925McuRxPendingCount(&t) == 0u);

        /* Malformed short frame: EINVAL, pending untouched. */
        assert(mwx7925McuRxPendingAdd(&t, cmdScan, 6, &slot));
        initRxd(rx, 44, 0x01, 6, 0, 0x01);
        assert(mwx7925McuRxDispatch(&t, rx, 40, false, &d) ==
               MWX7925_MCU_RX_EINVAL);
        assert(d.result == MWX7925_MCU_RX_EINVAL && !d.matched);
        assert(d.frame.route == MWX7925_MCU_RX_ROUTE_DROP);
        assert(mwx7925McuRxPendingCount(&t) == 1u);
        mwx7925McuRxPendingCancelAll(&t);

        /* Patch response through dispatch (41 bytes, patch result byte). */
        assert(mwx7925McuRxPendingAdd(&t, cmdPatch, 9, &slot));
        initRxd(rx, 41, 0x01, 9, 0, 0x01);
        rx[40] = 0x01;
        assert(mwx7925McuRxDispatch(&t, rx, 41, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(d.matched && d.cmd == cmdPatch);
        assert(d.frame.hasPayload == false);
        assert(d.response.hasPatchRet && d.response.patchRet == 0x01u &&
               d.response.payloadOffset == 40u &&
               d.response.payloadLen == 1u);
        assert(mwx7925McuRxPendingCount(&t) == 0u);

        /* Null out pointer still consumes a matched response. */
        assert(mwx7925McuRxPendingAdd(&t, cmdScan, 10, &slot));
        initRxd(rx, 44, 0x01, 10, 0, 0x01);
        assert(mwx7925McuRxDispatch(&t, rx, 44, false, 0) ==
               MWX7925_MCU_RX_OK);
        assert(mwx7925McuRxPendingCount(&t) == 0u);

        /* Null table: unsolicited OK, response EAGAIN. */
        initRxd(rx, 44, 0x0e, 1, 0x04, 0);
        assert(mwx7925McuRxDispatch(0, rx, 44, false, &d) ==
               MWX7925_MCU_RX_OK);
        assert(!d.matched && d.frame.unsolicited);
        initRxd(rx, 44, 0x01, 1, 0, 0);
        assert(mwx7925McuRxDispatch(0, rx, 44, false, &d) ==
               MWX7925_MCU_RX_EAGAIN);
        assert(!d.matched);
    }

    printf("MWX_7925_MCU_RX_TEST_OK\n");
    return 0;
}
