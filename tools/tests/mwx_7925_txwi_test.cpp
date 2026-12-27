#include <cassert>
#include <cstdio>
#include <cstring>
#include "kext/AirportMtk7922/hal_mwx/Mwx7925Txwi.h"

static Mwx7925TxwiParams
defaultParams(const uint8_t *data, uint32_t len, uint16_t fc, uint8_t hdrLen,
              uint8_t tid)
{
    Mwx7925TxwiParams p;
    memset(&p, 0, sizeof(p));
    p.frame.data = data;
    p.frame.len = len;
    p.frame.fc = fc;
    p.frame.hdrLen = hdrLen;
    p.frame.tid = tid;
    p.omacIdx = 0;
    p.bandIdx = 0;
    p.wmmIdx = 0;
    p.ac = 0;
    p.pid = 0;
    p.isMmio = true;
    return p;
}

static uint16_t
rdLe16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main()
{
    uint8_t buf[128];
    memset(buf, 0, sizeof(buf));
    Mwx7925Txwi t;

    /* Constants sanity. */
    assert(MWX7925_TXWI_DWORDS == 8u);
    assert(MWX7925_TXWI_BYTES == 32u);
    assert(MWX7925_TXWI_MAX_WMM_SETS == 4u);
    assert(MWX7925_TXWI_BASIC_RATES_TBL == 14u);
    assert(MWX7925_TXWI_PKTID_FIRST == 3u);
    assert(MWX7925_TXWI_TX_NORMAL == 0u);
    assert(MWX7925_TXWI_TX_ADDBA == 2u);
    assert(MWX7925_TXWI_NAN_MAX_TX_TIME == 46u);

    /* A: unicast QoS data, plain, AC1/WMM1, band 1, non-MLD vif. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.wlanIdx = 0x123;
        p.omacIdx = 2;
        p.bandIdx = 1;
        p.wmmIdx = 1;
        p.ac = 1;
        p.vifPresent = true;
        p.vifMld = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x0c000084u);  /* q=6, CT, bytes=132 */
        assert(t.d[1] == 0x04ad9123u);  /* hdr11, hi13, tid5, tgid1 */
        assert(t.d[2] == 0x00000028u);  /* data/QoS */
        assert(t.d[3] == 0x00007800u);  /* rem=15 only */
        assert(t.d[4] == 0u);
        assert(t.d[5] == 0u);
        assert(t.d[6] == 0x0000001cu);  /* DAS|MSDU_CNT=1|DIS_MAT */
        assert(t.d[7] == 0u);
    }

    /* B: encrypted unicast QoS data with pid=5 (status host, BA off). */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.wlanIdx = 0x123;
        p.omacIdx = 2;
        p.bandIdx = 1;
        p.wmmIdx = 1;
        p.ac = 1;
        p.vifPresent = true;
        p.hasKey = true;
        p.wcidAmsdu = true;
        p.pid = 5;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x04ad9123u);
        assert(t.d[3] == 0x10007802u);  /* PROTECT, BA_DISABLE, amsdu cleared */
        assert(t.d[5] == 0x00000405u);  /* STATUS_HOST | 5 */
        assert(t.d[6] == 0x0000001cu);
    }

    /* C: multicast robust mgmt with AES-CMAC key -> BIP, BCM, fixed rate. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 80, 0x00c0, 24, 0); /* deauth */
        uint8_t mcast[6] = {0x01, 0x00, 0x5e, 0x00, 0x00, 0x01};
        memcpy(buf, mcast, sizeof(mcast));
        p.frame.multicast = true;
        p.frame.robustMgmt = true;
        p.wlanIdx = 0x200;
        p.hasKey = true;
        p.keyAesCmac = true;
        p.vifPresent = true;
        p.mcastRatesIdx = 17;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x810c8200u);  /* FIXED | BIP | hi12 | tid0 */
        assert(t.d[2] == 0x0000000cu);
        assert(t.d[3] == 0x10007810u);  /* PROTECT cleared, BCM, BA_DISABLE */
        assert(t.d[5] == 0u);
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (17u << 16));
        assert(t.d[6] == 0x0011001cu);

        /* Without AES-CMAC the key remains protect, no BIP. */
        p.keyAesCmac = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_BIP) == 0u);
        assert(t.d[3] == 0x10007812u);

        /* Not robust -> no BIP. */
        p.keyAesCmac = true;
        p.frame.robustMgmt = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_BIP) == 0u);
        assert(t.d[3] == 0x10007812u);

        /* Unicast robust -> no BIP. */
        p.frame.robustMgmt = true;
        p.frame.multicast = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_BIP) == 0u);
        assert(t.d[3] == 0x10007802u);
    }

    /* D: beacon frame -> FW/BCN0, rem count mask, beacon rate table. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 300, 0x0080, 24, 0);
        p.frame.multicast = true;
        p.wlanIdx = 0x55;
        p.beacon = true;
        p.vifPresent = true;
        p.vifMld = true;              /* q_idx in ALT X0..BCN0 -> DIS_MAT */
        p.beaconRatesIdx = 18;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x2580014cu);  /* FW, q=0x12, bytes=332 */
        assert(t.d[1] == 0x800c8055u);  /* FIXED, hi12, tid0 */
        assert(t.d[2] == 0x00000008u);  /* mgmt/beacon */
        assert(t.d[3] == 0x1000f810u);  /* rem=31, BCM, BA_DISABLE */
        assert(t.d[6] == 0x0012001cu);

        /* In-band discovery takes precedence over beacon. */
        p.inbandDisc = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x2180014cu);  /* FW, q=0x10, bytes=332 */

        /* Beacon rate selection falls back to basic when beacon idx 0. */
        p.inbandDisc = false;
        p.beaconRatesIdx = 0;
        p.basicRatesIdx = 15;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (15u << 16));
    }

    /* F: PSD queue maps to ALT X0 with CT format. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.psd = true;
        p.vifPresent = true;
        p.vifMld = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x20000084u);  /* CT, q=0x10 */
        assert(t.d[5] == 0u);
        assert(t.d[6] == 0x0000001cu);  /* q in 0x10..0x12 -> DIS_MAT */

        /* deauth-on-AC bypasses PSD, normal q=3, MLD -> no DIS_MAT. */
        p.deauthOnAc = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x06000084u);
        assert(t.d[6] == 0x00000014u);

        /* Non-MMIO uses SF (1) packet format. */
        p.deauthOnAc = false;
        p.isMmio = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x20800084u);  /* SF, q=0x10 */
    }

    /* H: 802.3 frame conversion with WME -> QoS data, ETH_802_3 bit. */
    {
        uint8_t eth[60];
        memset(eth, 0, sizeof(eth));
        eth[12] = 0x08;
        eth[13] = 0x00;
        Mwx7925TxwiParams p = defaultParams(eth, 60, 0, 0, 3);
        p.frame.is8023 = true;
        p.frame.staWme = true;
        p.wlanIdx = 0x33;
        p.ac = 2;
        p.vifPresent = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[0] == 0x0200005cu);  /* q=1, bytes=92 */
        assert(t.d[1] == 0x00700033u);  /* tid3, ETH_802_3, fmt 802.3 */
        assert(t.d[2] == 0x00000028u);  /* data/QoS data */
        assert(t.d[3] == 0x00007800u);  /* no BCM/fixed in 802.3 path */
        assert(t.d[6] == 0x0000001cu);

        /* Ethertype below 0x0600 and no WME -> no ETH bit, data subtype. */
        eth[12] = 0x05;
        eth[13] = 0xff;
        p.frame.staWme = false;
        p.frame.tid = 7;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x00e00033u);
        assert(t.d[2] == 0x00000020u);

        /* Boundary ethertype 0x0600 sets ETH_802_3. */
        eth[12] = 0x06;
        eth[13] = 0x00;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_ETH_802_3) != 0u);
    }

    /* I: injected data frame -> SN_VALID + sequence, HW_AMSDU cleared. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 64, 0x0008, 24, 0);
        p.frame.injected = true;
        p.frame.seqCtrl = 0x1230;
        p.wcidAmsdu = true;
        p.vifPresent = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[3] == 0x81237800u);  /* SN_VALID|seq=0x123, rem=15 */
        assert(t.d[1] == 0x000c8000u);  /* not fixed for unicast data */
    }

    /* J: ADDBA action request overrides TID to 2; other mgmt -> TID 0. */
    {
        uint8_t act[64];
        memset(act, 0, sizeof(act));
        act[24] = 3;  /* WLAN_CATEGORY_BACK */
        act[25] = 0;  /* WLAN_ACTION_ADDBA_REQ */
        Mwx7925TxwiParams p = defaultParams(act, 40, 0x00d0, 24, 7);
        p.wlanIdx = 0x77;
        p.omacIdx = 1;
        p.bandIdx = 1;
        p.vifPresent = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x824c9077u);  /* FIXED, tid=2 */
        assert(t.d[2] == 0x0000000du);  /* mgmt/action */
        assert(t.d[3] == 0x10007800u);  /* fixed rate -> BA_DISABLE */
        assert(t.d[6] == 0x000e0014u);  /* basic table 14, no vif */

        /* len 25 cannot carry action code -> mgmt normal TID 0. */
        p.frame.len = 25;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x820c9077u);

        /* Wrong action code -> TID 0. */
        p.frame.len = 40;
        act[25] = 1;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x820c9077u);

        /* Correct category/action but non-action frame -> TID 0. */
        act[25] = 0;
        p.frame.fc = 0x00c0; /* deauth */
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x820c9077u);
    }

    /* K: MT7928 flavor uses MSDU_CNT_V2/BW_V2 and clears mgmt AMSDU. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 40, 0x00d0, 24, 0);
        p.wlanIdx = 0x10;
        p.wcidAmsdu = true;
        p.isMt7928 = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x800c8010u);  /* FIXED, tid0 */
        assert(t.d[3] == 0x10007800u);  /* mgmt clears HW_AMSDU */
        assert(t.d[6] == 0x020e0404u);  /* BW_V2=8, rate=14, V2 cnt */

        /* Non-7928 keeps HW_AMSDU on mgmt frame. */
        p.isMt7928 = false;
        p.pid = 0;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[3] == 0x10007820u);
        assert(t.d[6] == 0x000e0014u);
    }

    /* L: NAN unicast management extends retries and bounds TX time. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 40, 0x00d0, 24, 0);
        p.nanVif = true;
        p.vifPresent = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[2] == 0x002e000du);  /* MAX_TX_TIME=46 | action */
        assert(t.d[3] == 0x1000f800u);  /* rem=31 | BA_DISABLE */
        assert(t.d[6] == 0x000e0014u);

        /* Multicast NAN mgmt does not get the override. */
        p.frame.multicast = true;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[2] & MWX7925_TXD2_MAX_TX_TIME_MASK) == 0u);
        assert(t.d[3] == 0x10007810u);

        /* Non-mgmt NAN frame does not get the override. */
        p.frame.multicast = false;
        p.frame.fc = 0x0088;
        p.frame.hdrLen = 26;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[2] & MWX7925_TXD2_MAX_TX_TIME_MASK) == 0u);
        assert(t.d[3] == 0x00007800u);
    }

    /* M: PID boundary: 2 is host-normal, 3 enables status/BA disable. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.wcidAmsdu = true;
        p.pid = 2;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[3] == 0x00007820u);
        assert(t.d[5] == 0x00000002u);
        p.pid = 3;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[3] == 0x10007800u);
        assert(t.d[5] == 0x00000403u);
    }

    /* Rate-table selection and fixed-rate trims. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.frame.useMinRate = true;
        p.vifPresent = false;
        p.basicRatesIdx = 22;
        p.mcastRatesIdx = 23;
        p.beaconRatesIdx = 24;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_FIXED_RATE) != 0u);
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (14u << 16));
        assert((t.d[3] & MWX7925_TXD3_BA_DISABLE) != 0u);

        /* With a vif, unicast data falls back to basic_rates_idx. */
        p.vifPresent = true;
        p.basicRatesIdx = 15;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (15u << 16));

        /* Multicast prefers mcast_rates_idx, then basic. */
        p.frame.fc = 0x0008;
        p.frame.hdrLen = 24;
        p.frame.multicast = true;
        p.mcastRatesIdx = 17;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (17u << 16));
        p.mcastRatesIdx = 0;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (15u << 16));

        /* Beacon prefers beacon_rates_idx when multicast idx is unset. */
        p.beacon = true;
        p.beaconRatesIdx = 18;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (18u << 16));
        p.beaconRatesIdx = 0;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[6] & MWX7925_TXD6_TX_RATE_MASK) == (15u << 16));
    }

    /* Injected BAR: control frame gets fixed rate + SN from start_seq. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 20, 0x0084, 16, 0);
        p.frame.injected = true;
        p.frame.seqCtrl = 0xabc0;
        p.vifPresent = false;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_FIXED_RATE) != 0u);
        assert(t.d[2] == 0x00000018u);  /* ctl type=1, subtype=8 */
        assert(t.d[3] == 0x9abc7800u);  /* SN_VALID | seq 0xabc | BA off */
        assert(t.d[6] == 0x000e0014u);
    }

    /* Band/OMAC/TGID edge cases. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.wlanIdx = 0x123;
        p.omacIdx = 2;
        p.bandIdx = 0xff;  /* auto -> no TGID */
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x04ad8123u);
        p.bandIdx = 0;     /* band 0 -> no TGID */
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x04ad8123u);
        p.bandIdx = 2;
        assert(mwx7925TxwiBuild(&p, &t));
        assert(t.d[1] == 0x04ada123u);
    }

    /* Header-info max and 62-byte boundary. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 62, 5);
        p.frame.tid = 15;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[1] & MWX7925_TXD1_HDR_INFO_MASK) == (31u << 16));
        /* tid 15 overlaps TID bit 24 = BIP bit (Linux overlay). */
        assert((t.d[1] & MWX7925_TXD1_BIP) != 0u);
    }

    /* Validation failures. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        assert(!mwx7925TxwiBuild(nullptr, &t));
        assert(!mwx7925TxwiBuild(&p, nullptr));

        p.frame.data = nullptr;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.data = buf;

        p.frame.len = 0xffffu - MWX7925_TXWI_BYTES + 1u;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.len = 0xffffu - MWX7925_TXWI_BYTES;
        assert(mwx7925TxwiBuild(&p, &t));
        assert((t.d[0] & MWX7925_TXD0_TX_BYTES_MASK) == 0xffffu);
        p.frame.len = 100;

        p.wlanIdx = 0x1000;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.wlanIdx = 0;

        p.ac = 4;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.ac = 0;
        p.wmmIdx = 4;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.wmmIdx = 0;

        p.frame.hdrLen = 0;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.hdrLen = 23;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.hdrLen = 64;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.hdrLen = 26;

        /* 802.3 requires at least 14 bytes (ethertype at 12). */
        p.frame.is8023 = true;
        p.frame.len = 13;
        assert(!mwx7925TxwiBuild(&p, &t));
        p.frame.len = 14;
        assert(mwx7925TxwiBuild(&p, &t));
        p.frame.len = 100;
        p.frame.is8023 = false;
    }

    /* Little-endian serialization. */
    {
        Mwx7925TxwiParams p = defaultParams(buf, 100, 0x0088, 26, 5);
        p.wlanIdx = 0x123;
        p.omacIdx = 2;
        p.bandIdx = 1;
        p.wmmIdx = 1;
        p.ac = 1;
        p.vifPresent = true;
        assert(mwx7925TxwiBuild(&p, &t));
        uint8_t out[32];
        memset(out, 0xaa, sizeof(out));
        mwx7925TxwiToBytes(&t, out);
        for (uint32_t i = 0; i < MWX7925_TXWI_DWORDS; i++)
            assert(rdLe32(out + i * 4) == t.d[i]);
        assert(rdLe16(out + 0) == 0x0084u);
        assert(rdLe16(out + 2) == 0x0c00u);
    }

        /* P10-4v: TXS request policy (mgmt/ctrl <=200 always; DATA only with
     * ICMP pending or forced; >200 never). */
    {
        assert(mwx7925TxwiWantStatus(false, 100, false, false, false));
        assert(mwx7925TxwiWantStatus(false, 200, false, false, false));
        assert(!mwx7925TxwiWantStatus(false, 201, false, false, false));
        assert(!mwx7925TxwiWantStatus(true, 100, false, false, false));
        assert(mwx7925TxwiWantStatus(true, 100, true, false, false));
        assert(!mwx7925TxwiWantStatus(true, 100, true, true, false));
        assert(mwx7925TxwiWantStatus(true, 100, false, false, true));
        assert(!mwx7925TxwiWantStatus(true, 300, false, false, true));
        assert(!mwx7925TxwiWantStatus(false, 300, true, false, true));
    }

printf("MWX_7925_TXWI_TEST_OK\n");
    return 0;
}
