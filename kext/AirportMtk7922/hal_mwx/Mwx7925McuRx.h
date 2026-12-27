/*
 * Mwx7925McuRx.h — P10 Connac3 (MT7925) MCU response matching and event
 * dispatch helpers.
 *
 * Mirrors Linux:
 *   - mt7925_mcu.c mt7925_mcu_rx_event(): frames shorter than
 *     offsetofend(struct mt7925_mcu_rxd, ext_eid) (41 bytes) are dropped;
 *     option MCU_UNI_CMD_UNSOLICITED_EVENT (BIT(2)) routes straight to the
 *     unsolicited event handler, everything else goes to mcu.res_q for the
 *     waiting MCU sender;
 *   - mt7925_mcu.c mt7925_mcu_parse_response(): PATCH_SEM_CONTROL (0x10) /
 *     PATCH_FINISH_REQ (0x07) and MT7928 CB_PATCH_SEM_CONTROL (0x30) /
 *     CB_PATCH_FINISH_REQ (0x32) need only 41 bytes, pull
 *     sizeof(rxd) - 4 (40) bytes and return the byte at offset 40 as the
 *     patch semaphore result; UNI status commands (DEV_INFO_UPDATE,
 *     BSS_INFO_UPDATE, STA_REC_UPDATE, OFFLOAD, SUSPEND, NAN) need an
 *     8-byte mt7925_mcu_uni_event after the 44-byte RXD, return EAGAIN when
 *     the event cid mismatches (except MT7928 CB patch commands, which
 *     allow a seq mismatch), and map uni_event.status via
 *     mt76_connac_mcu_status_err() (0 -> success, 0xc0000001 -> ENOLINK,
 *     other non-zero -> EREMOTEIO); other commands require 44 bytes and
 *     carry payload after the RXD;
 *   - mt76-mcu.c mt76_mcu_skb_send_and_get_msg(): errors equal to EAGAIN
 *     keep waiting for another response, any other result finishes the
 *     request.
 *
 * The result codes are abstract host constants (not kernel errno); the
 * Linux errno equivalents are noted in the enum.
 *
 * Header-only, kernel-independent and not yet wired into the driver.
 */
#ifndef Mwx7925McuRx_h
#define Mwx7925McuRx_h

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "Mwx7925Mcu.h"

#define MWX7925_MCU_CMD_CB_PATCH_SEM_CONTROL    0x30u
#define MWX7925_MCU_CMD_CB_PATCH_FINISH_REQ     0x32u
#define MWX7925_MCU_UNI_ID_NAN                  0x56u
#define MWX7925_MCU_UNI_CMD_NAN \
    MWX7925_MCU_UNI_CMD(MWX7925_MCU_UNI_ID_NAN)

#define MWX7925_MCU_STATUS_WLAN_FAILURE         0xc0000001u

#define MWX7925_MCU_RX_MIN_ROUTE_BYTES          41u /* thru ext_eid */
#define MWX7925_MCU_RX_PATCH_OFFSET             40u /* sizeof(rxd) - 4 */
#define MWX7925_MCU_RX_UNI_EVENT_BYTES          8u
#define MWX7925_MCU_RX_PENDING_MAX              8u

enum Mwx7925McuRxResult {
    MWX7925_MCU_RX_OK = 0,
    MWX7925_MCU_RX_EAGAIN = 1,      /* Linux -EAGAIN: keep waiting */
    MWX7925_MCU_RX_EINVAL = 2,      /* Linux -EINVAL: malformed frame */
    MWX7925_MCU_RX_ETIMEDOUT = 3,   /* Linux -ETIMEDOUT: no response */
    MWX7925_MCU_RX_ENOLINK = 4,     /* Linux -ENOLINK: wlan_failure */
    MWX7925_MCU_RX_EREMOTEIO = 5,   /* Linux -EREMOTEIO: other status */
    MWX7925_MCU_RX_EIO = 6          /* Linux -EIO: firmware-ready poll timeout */
};

enum Mwx7925McuRxRoute {
    MWX7925_MCU_RX_ROUTE_DROP = 0,
    MWX7925_MCU_RX_ROUTE_RESPONSE = 1,
    MWX7925_MCU_RX_ROUTE_UNSOLICITED = 2
};

struct Mwx7925McuRxFrameInfo {
    uint8_t route;
    uint8_t eid;
    uint8_t seq;
    uint8_t option;
    uint8_t extEid;
    bool unsolicited;
    bool isResult;
    bool hasPayload;
    uint8_t pad;
    uint32_t payloadOffset;     /* 44 when hasPayload, else 0 */
    uint32_t payloadLen;
};

struct Mwx7925McuRxOutcome {
    int result;
    uint8_t seq;                /* RXD seq */
    uint8_t eid;
    uint8_t option;
    uint8_t extEid;
    bool unsolicited;
    bool isResult;
    bool hasPatchRet;
    uint8_t patchRet;           /* byte at offset 40 (patch sem/finish) */
    bool hasUniStatus;
    uint8_t uniCid;
    uint8_t pad[2];
    uint32_t uniStatus;
    uint32_t payloadOffset;
    uint32_t payloadLen;
};

static inline int
mwx7925McuStatusErr(uint32_t status)
{
    if (status == 0u)
        return MWX7925_MCU_RX_OK;
    if (status == MWX7925_MCU_STATUS_WLAN_FAILURE)
        return MWX7925_MCU_RX_ENOLINK;
    return MWX7925_MCU_RX_EREMOTEIO;
}

/*
 * Classify an MCU RX event frame: requires at least 41 bytes (through
 * ext_eid); option BIT(2) means an unsolicited event (handled outside the
 * response queue), otherwise it is a response candidate.  Payload starts
 * after the 44-byte RXD when present.
 */
static inline bool
mwx7925McuRxClassify(const uint8_t *buf, uint32_t len,
                     struct Mwx7925McuRxFrameInfo *out)
{
    if (out)
        mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    if (!buf || !out || len < MWX7925_MCU_RX_MIN_ROUTE_BYTES) {
        if (out)
            out->route = MWX7925_MCU_RX_ROUTE_DROP;
        return false;
    }
    out->eid = buf[36];
    out->seq = buf[37];
    out->option = buf[38];
    out->extEid = buf[40];
    out->unsolicited =
        (out->option & MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT) != 0u;
    out->isResult = out->eid == MWX7925_MCU_UNI_EVENT_RESULT;
    out->route = out->unsolicited ? MWX7925_MCU_RX_ROUTE_UNSOLICITED :
                                    MWX7925_MCU_RX_ROUTE_RESPONSE;
    if (len >= MWX7925_MCU_RXD_FIXED_SIZE) {
        out->hasPayload = true;
        out->payloadOffset = MWX7925_MCU_RXD_FIXED_SIZE;
        out->payloadLen = len - MWX7925_MCU_RXD_FIXED_SIZE;
    } else {
        out->hasPayload = false;
        out->payloadOffset = 0;
        out->payloadLen = 0;
    }
    return true;
}

/*
 * MT7925 response parser (mt7925_mcu_parse_response).  Returns an
 * MWX7925_MCU_RX_* code and fills out when non-null.  Null buffer means
 * timeout (no response).  out->result mirrors the return value.
 */
static inline int
mwx7925McuParseResponse(uint32_t cmd, uint8_t seq, const uint8_t *buf,
                        uint32_t len, bool isMt7928,
                        struct Mwx7925McuRxOutcome *out)
{
    bool isPatchSem, isPatchFinish, isCbPatch, isPatch, isUniStatus;
    uint32_t minLen;
    int result;

    if (out)
        mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    if (!buf) {
        if (out) {
            out->result = MWX7925_MCU_RX_ETIMEDOUT;
            out->seq = seq;
        }
        return MWX7925_MCU_RX_ETIMEDOUT;
    }

    isPatchSem = (cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_SEM_CONTROL)) ||
                 (cmd == MWX7925_MCU_CMD_CB_PATCH_SEM_CONTROL);
    isPatchFinish = (cmd == MWX7925_MCU_CMD(MWX7925_MCU_CMD_PATCH_FINISH_REQ)) ||
                    (cmd == MWX7925_MCU_CMD_CB_PATCH_FINISH_REQ);
    isCbPatch = (cmd == MWX7925_MCU_CMD_CB_PATCH_SEM_CONTROL) ||
                (cmd == MWX7925_MCU_CMD_CB_PATCH_FINISH_REQ);
    isPatch = isPatchSem || isPatchFinish;

    minLen = isPatch ? MWX7925_MCU_RX_PATCH_OFFSET + 1u :
                       MWX7925_MCU_RXD_FIXED_SIZE;
    if (len < minLen) {
        if (out) {
            out->result = MWX7925_MCU_RX_EINVAL;
            out->seq = seq;
        }
        return MWX7925_MCU_RX_EINVAL;
    }

    if (out) {
        out->seq = buf[37];
        out->eid = buf[36];
        out->option = buf[38];
        out->extEid = buf[40];
        out->unsolicited =
            (out->option & MWX7925_MCU_UNI_CMD_UNSOLICITED_EVENT) != 0u;
        out->isResult = out->eid == MWX7925_MCU_UNI_EVENT_RESULT;
    }

    if (buf[37] != seq) {
        /* MT7928 tolerates a seq mismatch on CB patch responses only. */
        if (!isMt7928 || !isCbPatch) {
            if (out)
                out->result = MWX7925_MCU_RX_EAGAIN;
            return MWX7925_MCU_RX_EAGAIN;
        }
    }

    if (isPatch) {
        if (out) {
            out->hasPatchRet = true;
            out->patchRet = buf[MWX7925_MCU_RX_PATCH_OFFSET];
            out->payloadOffset = MWX7925_MCU_RX_PATCH_OFFSET;
            out->payloadLen = len - MWX7925_MCU_RX_PATCH_OFFSET;
            out->result = MWX7925_MCU_RX_OK;
        }
        return MWX7925_MCU_RX_OK;
    }

    isUniStatus = (cmd == MWX7925_MCU_UNI_CMD_DEV_INFO_UPDATE) ||
                  (cmd == MWX7925_MCU_UNI_CMD_BSS_INFO_UPDATE) ||
                  (cmd == MWX7925_MCU_UNI_CMD_STA_REC_UPDATE) ||
                  (cmd == MWX7925_MCU_UNI_CMD_OFFLOAD) ||
                  (cmd == MWX7925_MCU_UNI_CMD_SUSPEND) ||
                  (cmd == MWX7925_MCU_UNI_CMD_NAN);

    if (isUniStatus) {
        uint8_t cid;
        uint32_t status;
        if (len < MWX7925_MCU_RXD_FIXED_SIZE + MWX7925_MCU_RX_UNI_EVENT_BYTES) {
            if (out)
                out->result = MWX7925_MCU_RX_EINVAL;
            return MWX7925_MCU_RX_EINVAL;
        }
        cid = buf[MWX7925_MCU_RXD_FIXED_SIZE];
        status = mwx7925GetLe32(buf + MWX7925_MCU_RXD_FIXED_SIZE + 4u);
        if (out) {
            out->hasUniStatus = true;
            out->uniCid = cid;
            out->uniStatus = status;
            out->payloadOffset = MWX7925_MCU_RXD_FIXED_SIZE;
            out->payloadLen = len - MWX7925_MCU_RXD_FIXED_SIZE;
        }
        if ((uint8_t)(cmd & MWX7925_MCU_CMD_ID_MASK) != cid) {
            if (out)
                out->result = MWX7925_MCU_RX_EAGAIN;
            return MWX7925_MCU_RX_EAGAIN;
        }
        result = mwx7925McuStatusErr(status);
        if (out)
            out->result = result;
        return result;
    }

    if (out) {
        out->payloadOffset = MWX7925_MCU_RXD_FIXED_SIZE;
        out->payloadLen = len - MWX7925_MCU_RXD_FIXED_SIZE;
        out->result = MWX7925_MCU_RX_OK;
    }
    return MWX7925_MCU_RX_OK;
}

/* ---- pending wait table ------------------------------------------------ */
struct Mwx7925McuPending {
    uint32_t cmd;
    uint8_t seq;
    bool busy;
    bool waitResp;
};

struct Mwx7925McuRxTable {
    struct Mwx7925McuPending slots[MWX7925_MCU_RX_PENDING_MAX];
};

struct Mwx7925McuRxDispatchResult {
    int result;
    struct Mwx7925McuRxFrameInfo frame;
    struct Mwx7925McuRxOutcome response;
    uint32_t slotIdx;
    uint32_t cmd;
    bool matched;
};

static inline void
mwx7925McuRxTableInit(struct Mwx7925McuRxTable *table)
{
    if (!table)
        return;
    mwx7925McuZero((uint8_t *)table, (uint32_t)sizeof(*table));
}

/*
 * Register a wait_resp request.  seq must be 1..15 (mt7925_mcu_fill_message
 * skips 0) and must not already be pending.  Slots are 8; returns false
 * when full/invalid.
 */
static inline bool
mwx7925McuRxPendingAdd(struct Mwx7925McuRxTable *table, uint32_t cmd,
                       uint8_t seq, uint32_t *slotIdx)
{
    uint32_t i;
    if (!table || seq == 0u || seq > 15u)
        return false;
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        if (table->slots[i].busy && table->slots[i].seq == seq)
            return false;
    }
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        if (!table->slots[i].busy) {
            table->slots[i].cmd = cmd;
            table->slots[i].seq = seq;
            table->slots[i].busy = true;
            table->slots[i].waitResp = true;
            if (slotIdx)
                *slotIdx = i;
            return true;
        }
    }
    return false;
}

static inline bool
mwx7925McuRxPendingFind(const struct Mwx7925McuRxTable *table, uint8_t seq,
                        struct Mwx7925McuPending *out, uint32_t *slotIdx)
{
    uint32_t i;
    if (!table)
        return false;
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        const struct Mwx7925McuPending *s = &table->slots[i];
        if (s->busy && s->waitResp && s->seq == seq) {
            if (out)
                *out = *s;
            if (slotIdx)
                *slotIdx = i;
            return true;
        }
    }
    return false;
}

static inline bool
mwx7925McuRxPendingCancel(struct Mwx7925McuRxTable *table, uint8_t seq)
{
    uint32_t i;
    if (!table)
        return false;
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        if (table->slots[i].busy && table->slots[i].seq == seq) {
            table->slots[i].busy = false;
            table->slots[i].waitResp = false;
            table->slots[i].cmd = 0;
            table->slots[i].seq = 0;
            return true;
        }
    }
    return false;
}

static inline uint32_t
mwx7925McuRxPendingCancelAll(struct Mwx7925McuRxTable *table)
{
    uint32_t i, n = 0;
    if (!table)
        return 0u;
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        if (table->slots[i].busy)
            n++;
        table->slots[i].busy = false;
        table->slots[i].waitResp = false;
        table->slots[i].cmd = 0;
        table->slots[i].seq = 0;
    }
    return n;
}

static inline uint32_t
mwx7925McuRxPendingCount(const struct Mwx7925McuRxTable *table)
{
    uint32_t i, n = 0;
    if (!table)
        return 0u;
    for (i = 0; i < MWX7925_MCU_RX_PENDING_MAX; i++) {
        if (table->slots[i].busy)
            n++;
    }
    return n;
}

/* Timeout path: report ETIMEDOUT for seq and cancel its pending slot. */
static inline int
mwx7925McuRxTimeout(struct Mwx7925McuRxTable *table, uint8_t seq,
                    struct Mwx7925McuRxOutcome *out)
{
    if (out) {
        mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
        out->result = MWX7925_MCU_RX_ETIMEDOUT;
        out->seq = seq;
    }
    mwx7925McuRxPendingCancel(table, seq);
    return MWX7925_MCU_RX_ETIMEDOUT;
}

/*
 * Route one RX event frame and, for a response, match it against the
 * pending table by seq and run mwx7925McuParseResponse() with the stored
 * command.  Unsolicited events never consume a pending slot.  A response
 * result other than EAGAIN removes the pending slot; EAGAIN (wrong UNI
 * event cid) keeps waiting.
 */
static inline int
mwx7925McuRxDispatch(struct Mwx7925McuRxTable *table,
                     const uint8_t *buf, uint32_t len, bool isMt7928,
                     struct Mwx7925McuRxDispatchResult *out)
{
    struct Mwx7925McuRxFrameInfo fi;
    struct Mwx7925McuPending pend;
    uint32_t slot = 0;
    int res;

    if (out)
        mwx7925McuZero((uint8_t *)out, (uint32_t)sizeof(*out));
    if (!mwx7925McuRxClassify(buf, len, &fi)) {
        if (out) {
            out->frame = fi;
            out->result = MWX7925_MCU_RX_EINVAL;
        }
        return MWX7925_MCU_RX_EINVAL;
    }
    if (out)
        out->frame = fi;

    if (fi.unsolicited) {
        if (out) {
            out->result = MWX7925_MCU_RX_OK;
            out->matched = false;
        }
        return MWX7925_MCU_RX_OK;
    }

    if (!table || !mwx7925McuRxPendingFind(table, fi.seq, &pend, &slot)) {
        if (out)
            out->result = MWX7925_MCU_RX_EAGAIN;
        return MWX7925_MCU_RX_EAGAIN;
    }
    if (out) {
        out->matched = true;
        out->slotIdx = slot;
        out->cmd = pend.cmd;
    }

    res = mwx7925McuParseResponse(pend.cmd, pend.seq, buf, len, isMt7928,
                                  out ? &out->response : 0);
    if (out)
        out->result = res;
    if (res != MWX7925_MCU_RX_EAGAIN) {
        table->slots[slot].busy = false;
        table->slots[slot].waitResp = false;
        table->slots[slot].cmd = 0;
        table->slots[slot].seq = 0;
    }
    return res;
}

/* ---- TLV iterator over post-RXD payloads ------------------------------- */
struct Mwx7925McuTlvIter {
    const uint8_t *buf;
    uint32_t len;
    uint32_t offset;
    bool error;
};

static inline void
mwx7925McuTlvIterInit(struct Mwx7925McuTlvIter *it, const uint8_t *buf,
                      uint32_t len)
{
    if (!it)
        return;
    it->buf = buf;
    it->len = len;
    it->offset = 0;
    it->error = (buf == 0 && len > 0u);
}

/*
 * Return the next TLV via Mwx7925TlvView.  A len < 4 or a TLV extending
 * past the remaining bytes sets error and stops iteration.  Clean end of
 * buffer returns false with error == false.
 */
static inline bool
mwx7925McuTlvIterNext(struct Mwx7925McuTlvIter *it,
                      struct Mwx7925TlvView *out)
{
    uint32_t consumed = 0;
    if (!it || !out || it->error || !it->buf)
        return false;
    if (it->offset >= it->len)
        return false;
    if (!mwx7925TlvNext(it->buf + it->offset, it->len - it->offset,
                        &consumed, out)) {
        it->error = true;
        return false;
    }
    it->offset += consumed;
    return true;
}

#endif /* Mwx7925McuRx_h */
