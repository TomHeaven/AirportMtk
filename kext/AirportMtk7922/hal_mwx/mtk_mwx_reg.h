/*
 * mtk_mwx_reg.h — MediaTek MT7922 register definitions (B1/B3 subset).
 *
 * Source: OpenBSD sys/dev/pci/if_mwxreg.h (v1.27 2026/10/26, Claudio Jeker /
 * MediaTek / Felix Fietkau, ISC-style license — see .tmp/ref/openbsd-mwx/).
 * Only the registers needed for the ported bring-up steps are listed here;
 * import more from if_mwxreg.h as each step is ported.
 *
 * Ported steps (see PORTING-NOTES.md):
 *   B1  BAR0 map + HIF L1 remap register access + MT_HW_REV / MT_HW_CHIPID
 *   B3  MT_CONN_ON_LPCTL (fw / driver pmctrl handshake)
 *   B4  WFSYS reset (constants ready, function lands with B4)
 */
#ifndef MTK_MWX_REG_H
#define MTK_MWX_REG_H

/* PCI IDs */
#define MTK_VENDOR_MEDIATEK             0x14c3
#define MTK_DEVICE_MT7922               0x0616
#define MTK_DEVICE_MT7922_ALT           0x7922

/* Chip identification (accessed through the HIF L1 remap window) */
#define MT_HW_BOUND                     0x70010020
#define MT_HW_CHIPID                    0x70010200
#define MT_HW_REV                       0x70010204
#define MT_TOP_MISC2                    0x7001020c
#define MT_TOP_MISC2_FW_N9_RDY          0x3

/* Host interface interrupt control */
#define MT_MCU2HOST_SW_INT_ENA          0xd41f4
#define MT_MCU_CMD_WAKE_RX_PCIE         (1U << 0)
#define MT_MCU_CMD_STOP_DMA_FW_RELOAD   (1U << 1)
#define MT_MCU_CMD_STOP_DMA             (1U << 2)
#define MT_MCU_CMD                      0xd41f0
#define MT_WFDMA0_HOST_INT_STA          0xd4200
#define MT_WFDMA0_HOST_INT_ENA          0xd4204
#define MT_PCIE_MAC_INT_ENABLE          0x10188
#define HOST_RX_DONE_INT_ENA0           (1U << 0)
#define HOST_RX_DONE_INT_ENA2           (1U << 2)
#define HOST_RX_DONE_INT_ENA4           (1U << 22)
#define HOST_TX_DONE_INT_ENA16          (1U << 26)
#define HOST_TX_DONE_INT_ENA17          (1U << 27)
#define MCU2HOST_SW_INT_ENA             (1U << 29)
#define MT_INT_TX0_TO_TX14              0x7fff0
#define MT_INT_RX_DONE_DATA             HOST_RX_DONE_INT_ENA2
#define MT_INT_RX_DONE_WM               HOST_RX_DONE_INT_ENA0
#define MT_INT_RX_DONE_WM2              HOST_RX_DONE_INT_ENA4
#define MT_INT_RX_DONE_ALL              (MT_INT_RX_DONE_DATA | MT_INT_RX_DONE_WM | MT_INT_RX_DONE_WM2)
#define MT_INT_TX_DONE_MCU_WM           HOST_TX_DONE_INT_ENA17
#define MT_INT_TX_DONE_FWDL             HOST_TX_DONE_INT_ENA16
#define MT_INT_TX_DONE_ALL              (MT_INT_TX_DONE_MCU_WM | MT_INT_TX_DONE_FWDL | MT_INT_TX0_TO_TX14)
#define MT_INT_MCU_CMD                  MCU2HOST_SW_INT_ENA
#define MT_WFDMA_INTR_MASK              (MT_INT_RX_DONE_ALL | MT_INT_TX_DONE_ALL | MT_INT_MCU_CMD)

/* Firmware operation mode: must be NORMAL before firmware download (mwx_init_hardware) */
#define MT_SWDEF_MODE                   0x41f23c
#define MT_SWDEF_NORMAL_MODE            0

/* CONN_ON / LPCTL: MCU ownership handshake (B3) */
#define MT_CONN_ON_LPCTL                0x7c060010
#define PCIE_LPCR_HOST_SET_OWN          (1U << 0)
#define PCIE_LPCR_HOST_CLR_OWN          (1U << 1)
#define PCIE_LPCR_HOST_OWN_SYNC         (1U << 2)

/* WFSYS reset (B4) */
#define MT_WFSYS_SW_RST_B               0x18000140
#define WFSYS_SW_RST_B                  (1U << 0)
#define WFSYS_SW_INIT_DONE              (1U << 4)

/* TOP RGU power control (mt7915-style keyed WFSYS power-cycle; same TOP
 * RGU block 0x1800xxxx as MT_WFSYS_SW_RST_B). */
#define MT_TOP_RGU_PWR_CTRL             0x18000000
#define MT_TOP_RGU_PWR_KEY              (0x5746U << 16)
#define MT_TOP_RGU_PWR_SW_RST           (1U << 0)
#define MT_TOP_RGU_PWR_SW_PWR_ON        (3U << 2)
#define MT_TOP_RGU_PWR_HW_CTRL          (1U << 4)
#define MT_TOP_RGU_PWR_PWR_ON           (1U << 7)

/* HIF L1 remap window (MT7921/MT7922) — see if_mwx.c mt7921_map_reg_l1() */
#define MT7921_HIF_REMAP_L1             0xfe24c
#define MT7921_HIF_REMAP_L1_MASK        0x0000ffff
#define MT7921_HIF_REMAP_L1_SHIFT       0
#define MT7921_HIF_REMAP_BASE_L1        0x40000
#define MWX_HIF_REG_OFFSET(x)           ((x) & 0xffff)
#define MWX_HIF_REG_BASE(x)             (((x) >> 16) & 0xffff)

/* MCU retry budget used by the pmctrl loops */
#define MWX_MCU_INIT_RETRY_COUNT        10

/* MCU command: firmware scatter download (B7) */
#define MCU_CMD_FW_SCATTER              0x000000ee

/* ======================== B6: WFDMA / DMA rings ======================== */
#define MT_WFDMA0_RST                   0xd4100
#define MT_WFDMA0_RST_LOGIC_RST         (1U << 4)
#define MT_WFDMA0_RST_DMASHDL_ALL_RST   (1U << 5)
#define MT_WFDMA0_GLO_CFG               0xd4208
#define MT_WFDMA0_GLO_CFG_TX_DMA_EN     (1U << 0)
#define MT_WFDMA0_GLO_CFG_TX_DMA_BUSY   (1U << 1)
#define MT_WFDMA0_GLO_CFG_RX_DMA_EN     (1U << 2)
#define MT_WFDMA0_GLO_CFG_RX_DMA_BUSY   (1U << 3)
#define MT_WFDMA0_GLO_CFG_TX_WB_DDONE   (1U << 6)
#define MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK (1U << 11)
#define MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN (1U << 12)
#define MT_WFDMA0_GLO_CFG_RX_WB_DDONE   (1U << 13)
#define MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN (1U << 15)
#define MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2 (1U << 21)
#define MT_WFDMA0_GLO_CFG_OMIT_TX_INFO  (1U << 28)
#define MT_WFDMA0_CLK_GAT_DIS           (1U << 30)
#define MT_WFDMA0_GLO_CFG_CLK_GAT_DIS   (1U << 30)
#define MT_WFDMA0_GLO_CFG_DMA_SIZE(x)   (((x) & 0x3) << 4)
#define MT_WFDMA0_RST_DTX_PTR           0xd420c
#define MT_WFDMA0_PRI_DLY_INT_CFG0      0xd42f0
#define MT_WFDMA0_GLO_CFG_EXT0          0xd42b0
#define MT_WFDMA0_CSR_TX_DMASHDL_ENABLE (1U << 6)
#define MT_DMASHDL_SW_CONTROL           0x7c026004
#define MT_DMASHDL_DMASHDL_BYPASS       (1U << 28)
#define MT_WFDMA_DUMMY_CR               0x54000120
#define MT_WFDMA_NEED_REINIT            (1U << 1)
#define MT_WFDMA0_HOST_INT_ENA          0xd4204

#define MT_WFDMA0_TX_RING0_EXT_CTRL     0xd4600
#define MT_WFDMA0_TX_RING1_EXT_CTRL     0xd4604
#define MT_WFDMA0_TX_RING2_EXT_CTRL     0xd4608
#define MT_WFDMA0_TX_RING3_EXT_CTRL     0xd460c
#define MT_WFDMA0_TX_RING4_EXT_CTRL     0xd4610
#define MT_WFDMA0_TX_RING5_EXT_CTRL     0xd4614
#define MT_WFDMA0_TX_RING6_EXT_CTRL     0xd4618
#define MT_WFDMA0_TX_RING15_EXT_CTRL    0xd463c
#define MT_WFDMA0_TX_RING16_EXT_CTRL    0xd4640
#define MT_WFDMA0_TX_RING17_EXT_CTRL    0xd4644
#define MT_WFDMA0_RX_RING0_EXT_CTRL     0xd4680
#define MT_WFDMA0_RX_RING2_EXT_CTRL     0xd4688
#define MT_WFDMA0_RX_RING3_EXT_CTRL     0xd468c
#define MT_WFDMA0_RX_RING4_EXT_CTRL     0xd4690
#define MT_WFDMA0_RX_RING5_EXT_CTRL     0xd4694

#define MT_TX_DATA_RING_BASE            0xd4300
#define MT_TX_FWDL_RING_BASE            0xd4400
#define MT_TX_MCU_RING_BASE             0xd4410
#define MT_RX_FWDL_RING_BASE            0xd4500
#define MT_RX_DATA_RING_BASE            0xd4520
#define MT_RX_MCU_RING_BASE             0xd4540

#define MT_DMA_DESC_BASE                0
#define MT_DMA_RING_SIZE                4
#define MT_DMA_CPU_IDX                  8
#define MT_DMA_DMA_IDX                  12
#define MT_DMA_CTL_DMA_DONE             (1U << 31)
#define MT_DMA_CTL_LAST_SEC0            (1U << 30)
#define MT_DMA_CTL_SD_LEN0_SHIFT        16
#define MT_DMA_CTL_SD_LEN0(x)           ((((x) & 0x3fff)) << MT_DMA_CTL_SD_LEN0_SHIFT)
#define MT_RX_BUF_SIZE                  2048
/* Data-ring RX buffers: large enough for a full VHT A-MSDU MPDU (max 11454B
 * + 802.11 header + RX descriptor), so the hardware does not split it across
 * descriptors.  Allocated per ring slot (each 12 KB physically contiguous). */
#define MT_RX_DATA_BUF_SIZE             12288
/* Max reassembled RX frame (hardware splits frames > MT_RX_DATA_BUF_SIZE
 * across descriptors with LAST_SEC0=0 until the final fragment). */
#define MT_RX_ASM_MAX                   16384

#define MWX_TX_RING_COUNT               256
#define MWX_TX_FWDL_COUNT               16
/* Linux MT7921_RX_RING_SIZE=1536; our previous 256-deep ring overflowed on
 * AP bursts (rxpendmax=255/rxhigh=985) and stalled ACKs.  Use 1024 to keep
 * the single contiguous 2MB RX buffer allocation safely under the 32-bit
 * DMA mask while giving 4x headroom. */
#define MWX_RX_RING_COUNT               1024
#define MWX_RX_MCU_RING_COUNT           256
#define MWX_RX_FWDL_COUNT               16


/* ======================== B7b: firmware download ======================== */
#define MT_PCIE_MAC_PM                  0x10194
#define MT_PCIE_MAC_PM_L0S_DIS          (1U << 8)
#define MT_CONN_ON_MISC                 0x7c0600f0
#define MT_TOP_LPCR_HOST_BAND0          0x18060010
#define MT_TOP_LPCR_HOST_FW_OWN         0x0001
#define MT_TOP_LPCR_HOST_DRV_OWN        0x0002
#define MT_DMA_CTL_SD_LEN_MASK          0x00003fff
#define MT_DMA_CTL_LAST_SEC1            (1U << 14)
#define MT_DMA_CTL_SD_LEN1(x)           ((x) & MT_DMA_CTL_SD_LEN_MASK)

#define MCU_Q_QUERY                     0
#define MCU_Q_SET                       1
#define MCU_Q_NA                        3
#define CMD_S2D_IDX_H2N                 0
#define MCU_CMD_FIELD_ID_MASK           0x000000ff
#define MCU_CMD_FIELD_EXT_ID_MASK       0x0000ff00
#define MCU_GET_EXT_CMD(x)              (((x) & MCU_CMD_FIELD_EXT_ID_MASK) >> 8)
#define MCU_CMD_FIELD_QUERY             (1U << 16)
#define MCU_CMD_FIELD_UNI               (1U << 17)
#define MCU_CMD_FIELD_CE                (1U << 18)
/* P2 B8: NIC capabilities (MAC / PHY / band info) via MCU CE command */
#define MCU_CE_CMD_GET_NIC_CAPAB        0x0004008a
#define MT_NIC_CAP_TX_RESOURCE          0
#define MT_NIC_CAP_TX_EFUSE_ADDR        1
#define MT_NIC_CAP_COEX                 2
#define MT_NIC_CAP_SINGLE_SKU           3
#define MT_NIC_CAP_CSUM_OFFLOAD         4
#define MT_NIC_CAP_HW_VER               5
#define MT_NIC_CAP_SW_VER               6
#define MT_NIC_CAP_MAC_ADDR             7
#define MT_NIC_CAP_PHY                  8
#define MT_NIC_CAP_MAC                  9
#define MT_NIC_CAP_6G                   0x18
/* P2 B9: MCU init commands (OpenBSD mwx_init_hardware after nic capability) */
#define MCU_CE_CMD_FWLOG_2_HOST         0x000400c5
#define MCU_EXT_CMD_EFUSE_BUFFER_MODE   0x000021ed
#define EE_MODE_EFUSE                   0
#define EE_FORMAT_BIN                   0
#define EE_FORMAT_WHOLE                 1
#define EE_FORMAT_MULTIPLE              2
/* P3 pre-init: deep sleep / MAC init / channel domain (OpenBSD mwx_init) */
#define MCU_CE_CMD_CHIP_CONFIG          0x000400ca
#define MCU_CE_CMD_SET_PS_PROFILE       0x00040005
#define MCU_EXT_CMD_MAC_INIT_CTRL       0x000046ed
#define MCU_EXT_CMD_PROTECT_CTRL        0x00003eed
#define MCU_CE_CMD_SET_CHAN_DOMAIN      0x0004000f
#define MCU_CE_CMD_SET_RATE_TX_POWER    0x0004005d
#define UNI_CHIP_CONFIG_CHIP_CFG        2

/* P3 pre-init: MAC/band register init (mwx_mac_init / mac_init_band / reset_counters) */
#define MT_MDP_DCR0                     0x820cd000
#define MT_MDP_DCR0_DAMSDU_EN           (1U << 15)
#define MT_MDP_DCR0_RX_HDR_TRANS_EN     (1U << 19)
#define MT_MDP_DCR1                     0x820cd004
#define MT_MDP_DCR1_MAX_RX_LEN_MASK     0x0000fff8
#define MT_MDP_DCR1_MAX_RX_LEN_SHIFT    3
#define MT_BAND_BASE0                   0x820f0000
#define MT_BAND_BASE1                   0x820e0000
#define MT_BAND_OFF                     (MT_BAND_BASE0 - MT_BAND_BASE1)
#define MT_BAND_ADDR(_band, ofs)        (MT_BAND_BASE0 - (_band) * MT_BAND_OFF + (ofs))
/* TMAC register layout on MT7922/MT7961 hardware: verified empirically on
 * 2026-12-24 with MTRD/MTRB/MTRW — 0x40c8/0x40cc/0x4014/0x4010/0x400c/
 * 0x4018/0x4114/0x40e4 hold live timing values and writes to 0x40cc/0x4014
 * change TX delay; the mt7915-style offsets (0x4090/0x4094/0x40a4/0x40f4/
 * 0x409c/0x4098/0x41e0) read back zero and have no effect. This matches the
 * Linux mt7916_offs[] table (mt7916 shares the MT7922 TMAC layout). */
#define MT_TMAC_CTCR0(_band)            MT_BAND_ADDR(_band, 0x4114)
#define MT_TMAC_CTCR0_INS_DDLMT_REFTIME 0x0000003f
#define MT_TMAC_CTCR0_INS_DDLMT_EN      (1U << 17)
#define MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN (1U << 18)
#define MT_TMAC_CDTR(_band)             MT_BAND_ADDR(_band, 0x40c8)
#define MT_TMAC_ODTR(_band)             MT_BAND_ADDR(_band, 0x40cc)
#define MT_TMAC_ICR0(_band)             MT_BAND_ADDR(_band, 0x4014)
#define MT_TMAC_ICR1(_band)             MT_BAND_ADDR(_band, 0x4018)
#define MT_TMAC_TCR0(_band)             MT_BAND_ADDR(_band, 0x4000)
#define MT_TMAC_TRCR0(_band)            MT_BAND_ADDR(_band, 0x4010)
#define MT_TMAC_ATCR(_band)             MT_BAND_ADDR(_band, 0x400c)
#define MT_TMAC_ATCR_TXV_TOUT_MASK      0x000000ffU
#define MT_TMAC_TFCR0(_band)            MT_BAND_ADDR(_band, 0x40e4)
#define MT_TMAC_TCR0_TBTT_STOP_CTRL     (1U << 25)
/* AGG/ARB also use the mt7916 offset layout on MT7922/MT7961 (verified on
 * hardware 2026-12-24: ARB_SCR at 0x3000 — setting TX/RX disable stalls TX;
 * AGG_ACR0 at 0x2054 holds 0x004b0049 and accepts CFEND_RATE writes;
 * AGG_MRCR at 0x2068 — clearing stalls TX; old mt7915/mt792x offsets
 * 0x3080/0x2084/0x2098 had no effect). */
#define MT_AGG_PCR0(_band, _n)          MT_BAND_ADDR(_band, 0x2040 + ((_n) << 2))
#define MT_AGG_AWSCR0(_band, _n)        MT_BAND_ADDR(_band, 0x2030 + ((_n) << 2))
#define MT_AGG_ACR4(_band)              MT_BAND_ADDR(_band, 0x205c)
#define MT_AGG_MRCR(_band)              MT_BAND_ADDR(_band, 0x2068)
#define MT_AGG_PCR1_RTS0_NUM_THRES      0xff800000U
#define MT_AGG_PCR1_RTS0_LEN_THRES      0x000fffffU
#define MT_AGG_PCR1_RTS_OFF_VAL         0x0100092bU /* Linux init: pkt=2, len=0x92b */
#define MT_AGG_ATCR1(_band)             MT_BAND_ADDR(_band, 0x21a4)
#define MT_AGG_ATCR3(_band)             MT_BAND_ADDR(_band, 0x21a8)
#define MT_ARB_DRNGR0(_band, _n)        MT_BAND_ADDR(_band, 0x31e0 + ((_n) << 2))
/* Vendor MT7961 (MT7921/MT7922) ARB_AC_MODE: 0x820e315c (BN0 ARB +0x15c).
 * Vendor NIC_TX_PPDU_ENABLE writes 0x0, NIC_TX_PPDU_DISABLE writes 0xffff. */
#define MT_ARB_AC_MODE(_band)           MT_BAND_ADDR(_band, 0x315c)
#define MT_TIMEOUT_VAL_PLCP_MASK        0x0000ffff
#define MT_TIMEOUT_VAL_CCA_MASK         0xffff0000
#define MT_TIMEOUT_CCK_DEF_VAL          (231U | (48U << 16))
#define MT_TIMEOUT_OFDM_DEF_VAL         (60U | (28U << 16))
#define MT_IFS_EIFS_DEF                 360U
#define MT_IFS_RIFS_DEF                 (2U << 10)
#define MT_IFS_EIFS_CCK_SHIFT           0
#define MT_IFS_EIFS_CCK_MASK            0x000001ffU
#define MT_IFS_CCK_DEF_VAL              314U
#define MT_IFS_SIFS_SHIFT               16
#define MT_IFS_SLOT_SHIFT               24
#define MT_ARB_SCR(_band)               MT_BAND_ADDR(_band, 0x3000)
#define MT_ARB_SCR_TX_DISABLE           (1U << 8)
#define MT_ARB_SCR_RX_DISABLE           (1U << 9)
#define MT_AGG_ACR0(_band)              MT_BAND_ADDR(_band, 0x2054)
#define MT_AGG_ACR_CFEND_RATE_MASK      0x00003fff
#define MT_CFEND_RATE_DEFAULT           0x49U   /* OFDM 24M */
#define MT_DMA_DCR0(_band)              MT_BAND_ADDR(_band, 0x7000)
#define MT_DMA_DCR0_MAX_RX_LEN_MASK     0x0000fff8
#define MT_DMA_DCR0_MAX_RX_LEN_SHIFT    3
#define MT_DMA_DCR0_RXD_G5_EN           (1U << 23)
#define MT_MIB_SCR1(_band)              MT_BAND_ADDR(_band, 0xd004)
#define MT_MIB_TXDUR_EN                 0x0100
#define MT_MIB_RXDUR_EN                 0x0200
#define MT_MIB_SDR9(_band)              MT_BAND_ADDR(_band, 0xd02c)
#define MT_MIB_SDR36(_band)             MT_BAND_ADDR(_band, 0xd054)
#define MT_MIB_SDR37(_band)             MT_BAND_ADDR(_band, 0xd058)
#define MT_TX_AGG_CNT(_band, n)         MT_BAND_ADDR(_band, 0xd7dc + ((n) << 2))
#define MT_TX_AGG_CNT2(_band, n)        MT_BAND_ADDR(_band, 0xd7ec + ((n) << 2))
#define MT_WTBL_UPDATE                  0x820d4230
#define MT_WTBL_UPDATE_WLAN_IDX_MASK    0x000003ff
#define MT_WTBL_UPDATE_ADM_COUNT_CLEAR  (1U << 12)
#define MT_WTBL_UPDATE_BUSY             (1U << 31)
#define MT_WTBLOFF_TOP_RSCR(_band)      MT_BAND_ADDR(_band, 0x9008)
#define MT_WTBLOFF_TOP_RSCR_RCPI_MODE_MASK   (0x3U << 30)
#define MT_WTBLOFF_TOP_RSCR_RCPI_MODE_SHIFT  30
#define MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_MASK  (0x3U << 24)
#define MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_SHIFT 24
#define MT_WF_RMAC_MIB_TIME0(_band)     MT_BAND_ADDR(_band, 0x53c4)
#define MT_WF_RMAC_MIB_AIRTIME0(_band)  MT_BAND_ADDR(_band, 0x5380)
#define MT_WF_RMAC_MIB_RXTIME_CLR       (1U << 31)
#define MT_WF_RMAC_MIB_RXTIME_EN        (1U << 30)
#define MWX_WTBL_SIZE                   20
#define MT_SKU_POWER_LIMIT              161
#define MT_TX_PWR_BAND_2GHZ             1
#define MT_TX_PWR_BAND_5GHZ             2
#define MT_TX_PWR_BAND_6GHZ             3

/* P3 pre-init: UNI commands (mcu_uni_add_dev + set_tx/EDCA) */
#define MCU_UNI_CMD_DEV_INFO_UPDATE     0x00020001
#define MCU_UNI_CMD_BSS_INFO_UPDATE     0x00020002
#define MCU_UNI_CMD_SUSPEND             0x00020005
#define MCU_UNI_CMD_HIF_CTRL            0x00020007
#define UNI_HIF_CTRL_BASIC              0
#define MCU_CE_CMD_SET_EDCA_PARMS       0x0004001d
#define MCU_CMD_ACK                     0x01
#define MCU_CMD_UNI                     0x02
#define MCU_CMD_QUERY                   0x04
#define MCU_CMD_UNI_EXT_ACK             (MCU_CMD_ACK | MCU_CMD_UNI | MCU_CMD_QUERY)
#define MCU_UNI_CMD_UNSOLICITED_EVENT   (1U << 2)
#define UNI_BSS_INFO_BASIC              0
#define UNI_BSS_INFO_RLM                2
#define UNI_BSS_INFO_QBSS               15
#define UNI_BSS_INFO_IFS_TIME           23
#define UNI_BSS_INFO_PS                 21
#define UNI_BSS_INFO_BCNFT              22
#define DEV_INFO_ACTIVE                 0
#define STA_TYPE_STA                    (1U << 0)
#define NETWORK_INFRA                   (1U << 16)
#define PHY_MODE_A                      (1U << 0)
#define PHY_MODE_B                      (1U << 1)
#define PHY_MODE_G                      (1U << 2)
#define PHY_MODE_GN                     (1U << 3)
#define PHY_MODE_AN                     (1U << 4)
#define PHY_MODE_AC                     (1U << 5)
#define MCU_CE_CMD_SET_BSS_CONNECTED    0x00040016
#define MCU_CE_CMD_SET_BSS_ABORT        0x00040017
#define MWX_WTBL_RESERVED               19

/* P3 scan: hw scan CE commands + scan-done event ids */
#define MCU_CE_CMD_START_HW_SCAN        0x00040003
#define MCU_CE_CMD_CANCEL_HW_SCAN       0x0004001b
#define SCAN_FUNC_SPLIT_SCAN            0x20
#define MCU_EVENT_SCAN_DONE             0x0d
#define MCU_EVENT_SCHED_SCAN_DONE       0x23
#define MCU_UNI_EVENT_SCAN_DONE         0x0e
#define MT_WF_RFCR(_base)               MT_BAND_ADDR(_base, 0x5000)
#define MT_WF_RFCR_DROP_OTHER_BEACON    0x00000800
#define MCU_CMD_TARGET_ADDRESS_LEN_REQ  0x00000001
#define MCU_CMD_FW_START_REQ            0x00000002
#define MCU_CMD_PATCH_START_REQ         0x00000005
#define MCU_CMD_PATCH_FINISH_REQ        0x00000007
#define MCU_CMD_PATCH_SEM_CONTROL       0x00000010
#define MCU_PKT_ID                      0xa0
#define MT_TX_TYPE_CMD                  (2U << 23)
#define MT_TX_PORT_IDX_MCU              1
#define MT_TX_MCU_PORT_RX_Q0            0x20
#define MT_TXD0_TX_BYTES_MASK           0x0000ffff
#define MT_TXD0_Q_IDX_MASK              0xfe000000
#define MT_TXD0_Q_IDX(x)                (((x) << 25) & MT_TXD0_Q_IDX_MASK)
#define MT_HDR_FORMAT_CMD               (1U << 16)
#define MT_TXD1_LONG_FORMAT             (1U << 31)
#define MCU_PQ_ID(p, q)                 (((p) << 15) | ((q) << 10))
#define FW_START_OVERRIDE               0x01
#define FW_FEATURE_SET_ENCRYPT          0x1
#define FW_FEATURE_SET_KEY_IDX_MASK     0x06
#define FW_FEATURE_ENCRY_MODE           0x10
#define FW_FEATURE_OVERRIDE_ADDR        0x20
#define FW_FEATURE_NON_DL               0x40
#define PATCH_SEC_NOT_SUPPORT           0xffffffff
#define PATCH_SEC_TYPE_MASK             0x0000ffff
#define PATCH_SEC_TYPE_INFO             0x2
#define PATCH_SEC_ENC_TYPE_MASK         0xff000000
#define PATCH_SEC_ENC_TYPE_SHIFT        24
#define PATCH_SEC_ENC_TYPE_PLAIN        (0x00 << PATCH_SEC_ENC_TYPE_SHIFT)
#define PATCH_SEC_ENC_TYPE_AES          (0x01 << PATCH_SEC_ENC_TYPE_SHIFT)
#define PATCH_SEC_ENC_TYPE_SCRAMBLE     (0x02 << PATCH_SEC_ENC_TYPE_SHIFT)
#define DL_MODE_ENCRYPT                 0x01
#define DL_MODE_KEY_IDX_MASK            0x06
#define DL_MODE_KEY_IDX_SHIFT           1
#define DL_MODE_RESET_SEC_IV            0x08
#define DL_CONFIG_ENCRY_MODE_SEL        0x40
#define DL_MODE_NEED_RSP                0x80000000
/* P9a-2 firmware blob names moved to MwxFwNames.h */
#define MTK_MCU_RXD_SIZE                24

/* Ring descriptor, layout matches OpenBSD struct mwx_desc */
struct mtk_mwx_desc {
    uint32_t buf0;
    uint32_t ctrl;
    uint32_t buf1;
    uint32_t info;
} __attribute__((packed, aligned(4)));

/* ======================== P4: TX path + STA_REC_UPDATE ======================== */
#define MWX_MAX_INTERFACES              4
#define MWX_WTBL_STA                    (MWX_WTBL_RESERVED - MWX_MAX_INTERFACES)
#define MCU_UNI_CMD_STA_REC_UPDATE      0x00020003
#define MCU_EXT_CMD_CHANNEL_SWITCH      0x000008ed

/* txwi (connac2) bits, ported from OpenBSD if_mwxreg.h */
#define MT_PACKET_ID_FIRST              3
#define MT_MSDU_ID_VALID                (1U << 15)
#define MT_TXD_SIZE                     32
#define MT_TXD_LEN_LAST                 (1U << 15)
#define MT_TX_TYPE_CT                   (0U << 23)
#define MT_HDR_FORMAT_802_11            (2U << 16)
#define MT_TXD1_OWN_MAC_MASK            0x3f000000
#define MT_TXD1_OWN_MAC_SHIFT           24
#define MT_TXD1_TID_MASK                0x00700000
#define MT_TXD1_TID(x)                  (((x) << 20) & MT_TXD1_TID_MASK)
#define MT_TXD1_HDR_INFO(x)             (((x) << 11) & 0x0000f800)
#define MT_TXD1_WLAN_IDX_MASK           0x000003ff
#define MT_TXD2_FIX_RATE                (1U << 31)
#define MT_TXD2_HTC_VLD                 (1U << 13)
#define MT_TXD2_BIP                      (1U << 11)
#define MT_TXD2_MULTICAST                (1U << 10)
#define MT_TXD2_FRAME_TYPE(x)           (((x) << 4) & 0x00000030)
#define MT_TXD2_SUB_TYPE(x)             ((x) & 0x0000000f)
#define MT_TXD3_BA_DISABLE              (1U << 28)
#define MT_TXD3_SN_VALID                (1U << 31)
#define MT_TXD3_SEQ                     0x0fff0000
#define MT_TXD3_NO_ACK                  (1U << 0)
#define MT_TXD3_REM_TX_COUNT_MASK       0x0000f800
#define MT_TXD3_REM_TX_COUNT_SHIFT      11
#define MT_TXD3_PROTECT_FRAME           (1U << 1)
#define MT_TXD5_TX_STATUS_HOST          (1U << 10)
#define MT_TXD5_ADD_BA                  (1U << 14)
#define MT_TXD5_PID                     0x000000ff
#define MT_TXD6_FIXED_BW                (1U << 2)
#define MT_TXD6_LDPC                    (1U << 11)
#define MT_TXD6_TX_RATE_MASK            0x3fff0000
#define MT_TXD6_TX_RATE_SHIFT           16
#define MT_TXD7_TYPE(x)                 (((x) << 20) & 0x00300000)
#define MT_TXD7_SUB_TYPE(x)             (((x) << 16) & 0x000f0000)
/* P4 WPA2: rx descriptor decrypt/cipher flags + STA_REC_KEY TLV */
#define MT_RXD1_NORMAL_SEC_MODE_MASK    0x001f0000
#define MT_RXD1_NORMAL_SEC_MODE_SHIFT   16
#define MT_RXD1_NORMAL_CM               (1U << 23)
#define MT_RXD1_NORMAL_CLM              (1U << 24)
#define MT_RXD1_NORMAL_ICV_ERR          (1U << 25)
#define MT_RXD1_NORMAL_TKIP_MIC_ERR     (1U << 26)
#define MT_RXD1_NORMAL_FCS_ERR          (1U << 27)
#define STA_REC_KEY                     0x11
#define MCU_CIPHER_AES_CCMP             5

struct mtk_sta_rec_sec {
    uint16_t tag;
    uint16_t len;
    uint8_t add;
    uint8_t n_cipher;
    uint8_t rsv[2];
} __attribute__((packed));

struct mtk_sta_rec_sec_key {
    uint8_t cipher_id;
    uint8_t cipher_len;
    uint8_t key_id;
    uint8_t key_len;
    uint8_t key[32];
} __attribute__((packed));
#define MT_TX_RATE_MODE_MASK            0x000003c0
#define MT_TX_RATE_MODE_SHIFT           6
#define MT_TX_RATE_IDX_MASK             0x0000003f
#define MT_TX_RATE_NSS_SHIFT            10
#define MT_PHY_TYPE_CCK                 0
#define MT_PHY_TYPE_OFDM                1
#define MT_PHY_TYPE_HT                  2
#define MT_PHY_TYPE_VHT                 4
#define HW_BSSID_1                      1

/* channel switch / bandwidth / reason */
#define CMD_CBW_20MHZ                   0
#define CMD_CBW_40MHZ                   1
#define CMD_CBW_80MHZ                   2
#define CMD_CBW_160MHZ                  3
#define CH_SWITCH_NORMAL                0

/* STA REC TLVs (OpenBSD mt7921_mac_sta_update) */
#define STA_REC_BASIC                   0x00
#define STA_REC_RA                      0x01
#define STA_REC_STATE                   0x07
#define STA_REC_WTBL                    0x0d
#define STA_REC_PHY                     0x15
#define WTBL_GENERIC                    0x00
#define WTBL_RX                         0x01
#define WTBL_HDR_TRANS                  0x06
#define WTBL_SMPS                       0x0d
#define WTBL_BA                         0x08
#define WTBL_SET                        2
#define STA_REC_BA                      0x06
#define MT_BA_TYPE_ORIGINATOR           1
#define MT_BA_TYPE_RECIPIENT            2
#define RST_BA_MAC_TID_MATCH            0
#define WTBL_RESET_AND_SET              1
#define STA_TYPE_AP                     (1U << 1)
#define CONN_STATE_DISCONNECT           0
#define CONN_STATE_PORT_SECURE          2
#define EXTRA_INFO_VER                  (1U << 0)
#define EXTRA_INFO_NEW                  (1U << 1)
#define RA_LEGACY_OFDM                  0x3fc0
#define PHY_TYPE_BIT_HR_DSSS            (1U << 0)
#define PHY_TYPE_BIT_ERP                (1U << 1)
#define PHY_TYPE_BIT_OFDM               (1U << 3)
#define PHY_TYPE_BIT_HT                 (1U << 4)
#define PHY_TYPE_BIT_VHT                (1U << 5)

struct mtk_txwi_hdr {
    uint32_t txwi[8];
    uint16_t msdu_id[4];
    struct {
        uint32_t buf0;
        uint16_t len0;
        uint16_t len1;
        uint32_t buf1;
    } __attribute__((packed)) ptr[2];
} __attribute__((packed, aligned(4)));

struct mtk_sta_req_hdr {
    uint8_t bss_idx;
    uint8_t wlan_idx_lo;
    uint16_t tlv_num;
    uint8_t is_tlv_append;
    uint8_t muar_idx;
    uint8_t wlan_idx_hi;
    uint8_t rsv;
} __attribute__((packed));

struct mtk_tlv_hdr {
    uint16_t tag;
    uint16_t len;
} __attribute__((packed));

struct mtk_sta_rec_basic {
    struct mtk_tlv_hdr h;
    uint32_t conn_type;
    uint8_t conn_state;
    uint8_t qos;
    uint16_t aid;
    uint8_t peer_addr[6];
    uint16_t extra_info;
} __attribute__((packed));

struct mtk_sta_rec_ra_info {
    struct mtk_tlv_hdr h;
    uint16_t legacy;
    uint8_t rx_mcs_bitmask[10];
} __attribute__((packed));

#define STA_REC_HT                      0x09
struct mtk_sta_rec_ht {
    struct mtk_tlv_hdr h;
    uint16_t ht_cap;
    uint16_t rsv;
} __attribute__((packed));

#define STA_REC_VHT                     0x0a
struct mtk_sta_rec_vht {
    struct mtk_tlv_hdr h;
    uint32_t vht_cap;
    uint16_t vht_rx_mcs_map;
    uint16_t vht_tx_mcs_map;
    uint8_t rts_bw_sig;
    uint8_t rsv[3];
} __attribute__((packed));

#define WTBL_HT                         0x02
struct mtk_wtbl_ht {
    struct mtk_tlv_hdr h;
    uint8_t ht;
    uint8_t ldpc;
    uint8_t af;
    uint8_t mm;
    uint8_t rsv[4];
} __attribute__((packed));

#define WTBL_VHT                        0x03
struct mtk_wtbl_vht {
    struct mtk_tlv_hdr h;
    uint8_t ldpc;
    uint8_t dyn_bw;
    uint8_t vht;
    uint8_t txop_ps;
    uint8_t rsv[4];
} __attribute__((packed));

struct mtk_sta_rec_state {
    struct mtk_tlv_hdr h;
    uint32_t flags;
    uint8_t state;
    uint8_t vht_opmode;
    uint8_t action;
    uint8_t rsv;
} __attribute__((packed));

struct mtk_sta_rec_wtbl {
    struct mtk_tlv_hdr h;
    uint8_t wlan_idx_lo;
    uint8_t operation;
    uint16_t tlv_num;
    uint8_t wlan_idx_hi;
    uint8_t rsv[3];
} __attribute__((packed));

struct mtk_sta_rec_phy {
    struct mtk_tlv_hdr h;
    uint16_t basic_rate;
    uint8_t phy_type;
    uint8_t ampdu;
    uint8_t rts_policy;
    uint8_t rcpi;
    uint8_t rsv[2];
} __attribute__((packed));

struct mtk_wtbl_generic {
    struct mtk_tlv_hdr h;
    uint8_t peer_addr[6];
    uint8_t muar_idx;
    uint8_t skip_tx;
    uint8_t cf_ack;
    uint8_t qos;
    uint8_t mesh;
    uint8_t adm;
    uint16_t partial_aid;
    uint8_t baf_en;
    uint8_t aad_om;
} __attribute__((packed));

struct mtk_wtbl_rx {
    struct mtk_tlv_hdr h;
    uint8_t rcid;
    uint8_t rca1;
    uint8_t rca2;
    uint8_t rv;
    uint8_t rsv[4];
} __attribute__((packed));

struct mtk_wtbl_hdr_trans {
    struct mtk_tlv_hdr h;
    uint8_t to_ds;
    uint8_t from_ds;
    uint8_t no_rx_trans;
    uint8_t rsv;
} __attribute__((packed));

struct mtk_wtbl_smps {
    struct mtk_tlv_hdr h;
    uint8_t smps;
    uint8_t rsv[3];
} __attribute__((packed));

struct mtk_wtbl_ba {
    struct mtk_tlv_hdr h;
    uint8_t tid;
    uint8_t ba_type;
    uint8_t rsv0[2];
    uint16_t sn;
    uint8_t ba_en;
    uint8_t ba_winsize_idx;
    uint16_t ba_winsize;
    uint8_t peer_addr[6];
    uint8_t rst_ba_tid;
    uint8_t rst_ba_sel;
    uint8_t rst_ba_sb;
    uint8_t band_idx;
    uint8_t rsv1[4];
} __attribute__((packed));

struct mtk_sta_rec_ba {
    struct mtk_tlv_hdr h;
    uint8_t tid;
    uint8_t ba_type;
    uint8_t amsdu;
    uint8_t ba_en;
    uint16_t ssn;
    uint16_t winsize;
} __attribute__((packed));

#endif /* MTK_MWX_REG_H */
