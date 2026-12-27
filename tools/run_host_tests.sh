#!/bin/sh
# Host-side unit tests for pure header helpers (WCL parsing + P9a chip detection).
# Writes only under .tmp/host-tests/ inside the workspace.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$root/.tmp/host-tests"
export MWX_REPO_ROOT="$root"
mkdir -p "$out"
run_test() {
    name="$1"
    src="$root/tools/tests/$name.cpp"
    bin="$out/$name"
    clang++ -std=c++17 -fsanitize=address,undefined -fno-omit-frame-pointer \
        -I"$root" -o "$bin" "$src"
    "$bin"
}
run_test wcl_host_test
run_test mwx_hwtype_test
run_test mwx_fwnames_test
run_test mwx_dmalayout_test
run_test mwx_7925_reg_test
run_test mwx_7925_desc_test
run_test mwx_7925_dma_test
run_test mwx_7925_fw_test
run_test mwx_7925_rec_test
run_test mwx_7925_sta_test
run_test mwx_7925_fw_plan_test
run_test mwx_7925_cap_test
run_test mwx_7925_cfg_test
run_test mwx_7925_chan_test
run_test mwx_7925_txs_test
run_test mwx_7925_rxd_test
run_test mwx_7925_txwi_test
run_test mwx_7925_txp_test
run_test mwx_7925_fw_real_test
run_test mwx_7925_ring_test
run_test mwx_7925_mcu_frame_test
run_test mwx_7925_mcu_rx_test
run_test mwx_7925_fw_load_test
run_test mwx_7925_pwr_test
echo "HOST_TESTS_OK"
