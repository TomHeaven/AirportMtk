#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925FwPlan.h"

static void putBe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static void putBe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

int main()
{
    assert(MWX7925_FW_SCATTER_MAX == 4096u);

    // ---- synthetic patch: hdr(96) + 2 secs(128) + data(16 + 5000) ----
    static uint8_t patch[96 + 128 + 16 + 5000];
    memset(patch, 0, sizeof(patch));
    memcpy(patch, "2026-12-26 10:00", 16);
    memcpy(patch + 16, "7925", 4);
    putBe32(patch + 20, 0x00010002u);
    putBe32(patch + 44, 2); // n_region
    uint8_t *s0 = patch + 96;
    putBe32(s0 + 0, 2);
    putBe32(s0 + 4, 224);
    putBe32(s0 + 8, 16);
    putBe32(s0 + 12, 0x00200000u);
    putBe32(s0 + 16, 16);
    putBe32(s0 + 20, 0);
    putBe32(s0 + 24, 16);
    uint8_t *s1 = patch + 160;
    putBe32(s1 + 0, 2);
    putBe32(s1 + 4, 240);
    putBe32(s1 + 8, 5000);
    putBe32(s1 + 12, 0x00100000u);
    putBe32(s1 + 16, 5000);
    putBe32(s1 + 20, 0x01000002u); // AES, key idx 2
    putBe32(s1 + 24, 5000);
    for (unsigned i = 0; i < sizeof(patch) - 224; i++)
        patch[224 + i] = (uint8_t)(i * 3 + 1);

    // ---- synthetic RAM: data(20+8+5000) + 3 regions(120) + trailer(36) ----
    static uint8_t ram[5028 + 120 + 36];
    memset(ram, 0, sizeof(ram));
    for (unsigned i = 0; i < 5028; i++)
        ram[i] = (uint8_t)(i * 7 + 3);
    uint8_t *r0 = ram + 5028;
    mwx7925PutLe32(r0 + 16, 0x00200000u);
    mwx7925PutLe32(r0 + 20, 20);
    r0[24] = 0x01; // SET_ENCRYPT
    uint8_t *r1 = ram + 5068;
    mwx7925PutLe32(r1 + 16, 0x00800000u);
    mwx7925PutLe32(r1 + 20, 8);
    r1[24] = 0x60; // OVERRIDE_ADDR | NON_DL (skipped)
    uint8_t *r2 = ram + 5108;
    mwx7925PutLe32(r2 + 16, 0x00400000u);
    mwx7925PutLe32(r2 + 20, 5000);
    r2[24] = 0x20; // OVERRIDE_ADDR
    uint8_t *tr = ram + 5148;
    tr[0] = 0x05;
    tr[1] = 0x01;
    tr[2] = 3;
    tr[3] = 0x02;
    tr[4] = 0x01;
    memcpy(tr + 7, "20261202", 8);
    memcpy(tr + 17, "2026-12-02 12:3", 15);
    mwx7925PutLe32(tr + 32, 0x12345678u);

    // Query count without storage.
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram), 0, 0) == 14);
    assert(mwx7925FwPlanBuild(0, sizeof(patch), ram, sizeof(ram), 0, 0) == -1);
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), 0, sizeof(ram), 0, 0) == -1);

    struct Mwx7925FwPlanOp ops[16];
    memset(ops, 0xee, sizeof(ops));
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram),
                              ops, 16) == 14);

    // 0: PATCH_SEM_GET
    assert(ops[0].kind == MWX7925_FW_PLAN_SEM_GET && ops[0].src == 0);
    assert(ops[0].cmd == 0x10u && ops[0].payloadLen == 4u && ops[0].option == 1u);
    // 1-2: patch sec0 (addr 0x200000 -> PATCH_START_REQ 0x05, plain)
    assert(ops[1].kind == MWX7925_FW_PLAN_INIT_DL && ops[1].src == 0);
    assert(ops[1].cmd == 0x05u && ops[1].payloadLen == 12u);
    assert(ops[1].addr == 0x00200000u && ops[1].len == 16u &&
           ops[1].mode == 0x80000000u);
    assert(ops[2].kind == MWX7925_FW_PLAN_SCATTER && ops[2].cmd == 0xeeu);
    assert(ops[2].payloadLen == 16u && ops[2].len == 16u &&
           ops[2].srcOffset == 224u && ops[2].scatterSrc == patch + 224);
    // 3-5: patch sec1 (addr 0x100000 -> TARGET_ADDRESS_LEN_REQ 0x01, AES key2)
    assert(ops[3].kind == MWX7925_FW_PLAN_INIT_DL && ops[3].cmd == 0x01u);
    assert(ops[3].addr == 0x00100000u && ops[3].len == 5000u &&
           ops[3].mode == 0x8000000du);
    assert(ops[4].kind == MWX7925_FW_PLAN_SCATTER &&
           ops[4].payloadLen == 4096u && ops[4].srcOffset == 240u &&
           ops[4].scatterSrc == patch + 240);
    assert(ops[5].kind == MWX7925_FW_PLAN_SCATTER &&
           ops[5].payloadLen == 904u && ops[5].srcOffset == 4336u &&
           ops[5].scatterSrc == patch + 4336);
    // 6: PATCH_FINISH, 7: SEM_RELEASE
    assert(ops[6].kind == MWX7925_FW_PLAN_PATCH_FINISH &&
           ops[6].cmd == 0x07u && ops[6].payloadLen == 4u);
    assert(ops[7].kind == MWX7925_FW_PLAN_SEM_RELEASE &&
           ops[7].cmd == 0x10u && ops[7].payloadLen == 4u &&
           ops[7].option == 0u);
    // 8-9: RAM r0 (0x200000 -> 0x05, encrypt mode, len 20, dataOffset 0)
    assert(ops[8].kind == MWX7925_FW_PLAN_INIT_DL && ops[8].src == 1);
    assert(ops[8].cmd == 0x05u && ops[8].addr == 0x00200000u &&
           ops[8].len == 20u && ops[8].mode == 0x80000009u);
    assert(ops[9].kind == MWX7925_FW_PLAN_SCATTER && ops[9].src == 1);
    assert(ops[9].payloadLen == 20u && ops[9].srcOffset == 0u &&
           ops[9].scatterSrc == ram + 0);
    // r1 is NON_DL -> skipped (no ops), dataOffset still advances.
    // 10-12: RAM r2 (0x400000 -> 0x01, len 5000, dataOffset 28)
    assert(ops[10].kind == MWX7925_FW_PLAN_INIT_DL && ops[10].src == 1);
    assert(ops[10].cmd == 0x01u && ops[10].addr == 0x00400000u &&
           ops[10].len == 5000u && ops[10].mode == 0x80000000u);
    assert(ops[11].kind == MWX7925_FW_PLAN_SCATTER &&
           ops[11].payloadLen == 4096u && ops[11].srcOffset == 28u &&
           ops[11].scatterSrc == ram + 28);
    assert(ops[12].kind == MWX7925_FW_PLAN_SCATTER &&
           ops[12].payloadLen == 904u && ops[12].srcOffset == 4124u &&
           ops[12].scatterSrc == ram + 4124);
    // 13: FW_START (override from r2)
    assert(ops[13].kind == MWX7925_FW_PLAN_FW_START && ops[13].cmd == 0x02u);
    assert(ops[13].payloadLen == 8u && ops[13].addr == 0x00400000u &&
           ops[13].option == MWX7925_FW_START_OVERRIDE);

    // Payload encoding checks.
    uint8_t pay[4096];
    memset(pay, 0xcc, sizeof(pay));
    assert(mwx7925FwPlanFillPayload(&ops[0], pay, sizeof(pay)));
    assert(mwx7925GetLe32(pay) == 1u);
    assert(mwx7925FwPlanFillPayload(&ops[7], pay, sizeof(pay)));
    assert(mwx7925GetLe32(pay) == 0u);
    assert(mwx7925FwPlanFillPayload(&ops[3], pay, sizeof(pay)));
    assert(mwx7925GetLe32(pay + 0) == 0x00100000u);
    assert(mwx7925GetLe32(pay + 4) == 5000u);
    assert(mwx7925GetLe32(pay + 8) == 0x8000000du);
    memset(pay, 0xcc, sizeof(pay));
    assert(mwx7925FwPlanFillPayload(&ops[6], pay, sizeof(pay)));
    assert(mwx7925GetLe32(pay) == 0u);
    memset(pay, 0xcc, sizeof(pay));
    assert(mwx7925FwPlanFillPayload(&ops[13], pay, sizeof(pay)));
    assert(mwx7925GetLe32(pay + 0) == MWX7925_FW_START_OVERRIDE);
    assert(mwx7925GetLe32(pay + 4) == 0x00400000u);
    // Scatter copies the exact source bytes; capacity is enforced.
    assert(!mwx7925FwPlanFillPayload(&ops[5], pay, 903));
    memset(pay, 0xcc, sizeof(pay));
    assert(mwx7925FwPlanFillPayload(&ops[5], pay, 904));
    assert(memcmp(pay, patch + 4336, 904) == 0);
    assert(mwx7925FwPlanFillPayload(&ops[2], pay, 16));
    assert(memcmp(pay, patch + 224, 16) == 0);
    assert(mwx7925FwPlanFillPayload(&ops[9], pay, 20));
    assert(memcmp(pay, ram, 20) == 0);
    assert(!mwx7925FwPlanFillPayload(&ops[3], pay, 11));
    assert(!mwx7925FwPlanFillPayload(0, pay, sizeof(pay)));
    assert(!mwx7925FwPlanFillPayload(&ops[0], 0, sizeof(pay)));
    struct Mwx7925FwPlanOp badop = ops[0];
    badop.kind = 99;
    assert(!mwx7925FwPlanFillPayload(&badop, pay, sizeof(pay)));

    // Partial fill: returns full count, only first 3 entries written.
    struct Mwx7925FwPlanOp part[4];
    memset(part, 0xee, sizeof(part));
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram),
                              part, 3) == 14);
    assert(part[0].kind == MWX7925_FW_PLAN_SEM_GET &&
           part[1].kind == MWX7925_FW_PLAN_INIT_DL &&
           part[2].kind == MWX7925_FW_PLAN_SCATTER);
    assert(part[3].kind == 0xee);

    // Invalid images rejected before planning.
    assert(mwx7925FwPlanBuild(patch, 95, ram, sizeof(ram), ops, 16) == -1);
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, 35, ops, 16) == -1);
    putBe32(patch + 96, 3); // bad patch sec type
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram),
                              ops, 16) == -1);
    putBe32(patch + 96, 2);
    tr[2] = 4; // RAM region table too large
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram),
                              ops, 16) == -1);
    tr[2] = 3;
    assert(mwx7925FwPlanBuild(patch, sizeof(patch), ram, sizeof(ram),
                              ops, 16) == 14);

    printf("MWX_7925_FW_PLAN_TEST_OK\n");
    return 0;
}
