#!/usr/bin/env python3
"""Post-boot hardware validation for the Debug/Release diagnostic variants.

Usage: python3 -I tools/verify_variant_boot.py --variant debug|release [--wait 180] [--curl]

Checks:
  * boot/kext/hardware probe + MT7922 identity
  * MtkBuild matches expected variant
  * WPA2 association + port authorization + IPv4 + ping gateway (+ optional curl)
  * Debug: full diagnostic properties present (MtkTiming/MtkRing/MtkEvtLog/...)
  * Release: only allowlisted minimal properties present; debug properties absent
  * no new panic report since boot
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import time
from datetime import datetime

PROJECT = '/Volumes/Data/driver-dev/wifi'
OUT_DIR = os.path.join(PROJECT, '.tmp', 'variant-verify')
IFACE = 'en3'
ALLOWLIST = {
    'MtkBuild', 'MtkInterface', 'MtkHwType', 'MtkChipId', 'MtkHwRev',
    'MtkHwProbe', 'MtkFw', 'MtkFwSel', 'MtkMac', 'MtkWfsysRst', 'MtkDma',
    'MtkRxFill', 'MtkNicCap', 'MtkStaState', 'MtkWpa', 'MtkCrashDiag',
    'MtkPmReinit',
}
DEBUG_REQUIRED = [
    'MtkTiming', 'MtkRing', 'MtkEvtLog', 'MtkDeauth', 'MtkRxFrames',
    'MtkNewState', 'MtkBa', 'MtkTcpDiag', 'MtkWclDbg', 'MtkBss', 'MtkRssi',
    'MtkAwdlAbiDiag', 'MtkAwdlStage', 'MtkAwdlMIServiceRecordStatus',
    'MtkAwdlSlots', 'MtkAwdlHalStats',
]
DEBUG_PREFIXES = ['MtkAwdl', 'MtkMt7925', 'MtkWcl']
RELEASE_FORBIDDEN = [
    'MtkTiming', 'MtkRing', 'MtkEvtLog', 'MtkTcpDiag', 'MtkDeauth',
    'MtkRxFrames', 'MtkNewState', 'MtkBa', 'MtkTx', 'MtkBss', 'MtkRssi',
    'MtkCountry', 'MtkScanAll', 'MtkWclDbg', 'MtkWclJoinSel',
    'MtkAwdlAbiDiag', 'MtkAwdlStage', 'MtkAwdlMIServiceRecordStatus',
    'MtkAwdlSlots', 'MtkAwdlHalStats', 'MtkAwdlAutoArmed',
    'MtkAwdlProbeArmed', 'MtkAwdlChipMode',
]


def run(cmd, timeout=20):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                              errors='replace', timeout=timeout)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(cmd, 124, '', 'timeout')


def ioreg_props():
    """Return {key: value} for all Mtk* properties on AirportMtk7922."""
    r = run(f"ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null")
    out = {}
    for line in r.stdout.splitlines():
        m = re.search(r'"([A-Za-z0-9_]+)"\s*=\s*(.*)$', line)
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        if not k.startswith('Mtk'):
            continue
        if v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        out[k] = v
    return out


def boot_epoch():
    r = run("sysctl -n kern.boottime")
    m = re.search(r'sec = (\d+)', r.stdout)
    return int(m.group(1)) if m else 0


def boot_uuid():
    return run("sysctl -n kern.bootsessionuuid").stdout.strip()


def iface_ip():
    r = run(f"ifconfig {IFACE} 2>/dev/null")
    m = re.search(r'inet (\d+\.\d+\.\d+\.\d+)', r.stdout)
    return m.group(1) if m else ''


def hw_port_mac():
    r = run("/usr/sbin/networksetup -listallhardwareports 2>/dev/null")
    # blocks like: Hardware Port: Wi-Fi\nDevice: en3\nEthernet Address: ...
    for block in r.stdout.split('\n\n'):
        if re.search(r'^Device: ' + re.escape(IFACE) + r'$', block, re.M):
            m = re.search(r'Ethernet Address: ([0-9a-fA-F:]+)', block)
            if m:
                return m.group(1).lower()
    return ''


def wait_connected(wait_s):
    deadline = time.time() + wait_s
    while True:
        p = ioreg_props()
        wpa = p.get('MtkWpa', '')
        ip = iface_ip()
        if (p.get('MtkStaState') == 'RUN' and 'port=1' in wpa and
                'pair=1' in wpa and 'group=1' in wpa and ip):
            time.sleep(2)
            p2 = ioreg_props()
            if p2.get('MtkStaState') == 'RUN' and 'port=1' in p2.get('MtkWpa', ''):
                return p2
        if time.time() >= deadline:
            return p
        time.sleep(0.5)


def ping_gateway():
    r = run(f"/sbin/ping -b {IFACE} -c 3 -W 1000 10.67.1.1", timeout=15)
    ok = '0.0% packet loss' in r.stdout
    summary = ''
    for ln in r.stdout.splitlines():
        if 'packet loss' in ln:
            summary = ln.strip()
            break
    return ok, summary, r.stdout


def curl_test():
    r = run(f"curl --interface {IFACE} --max-time 8 -s -o /dev/null "
            f"-w 'http=%{{http_code}} bytes=%{{size_download}} time=%{{time_total}}' "
            f"-r 0-65535 http://mirrors.aliyun.com/ubuntu/ls-lR.gz", timeout=12)
    out = r.stdout.strip()
    return ('http=20' in out), out


def newest_panic_mtime():
    r = run("ls -t /Library/Logs/DiagnosticReports/panic* 2>/dev/null | head -n 1")
    p = r.stdout.strip()
    if not p or not os.path.exists(p):
        return None, 0.0
    return p, os.path.getmtime(p)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--variant', choices=['debug', 'release'], required=True)
    ap.add_argument('--wait', type=float, default=180.0)
    ap.add_argument('--curl', action='store_true')
    args = ap.parse_args()

    props = wait_connected(args.wait)
    ip = iface_ip()
    be = boot_epoch()
    bu = boot_uuid()
    hw_mac = hw_port_mac()
    errors = []
    notes = []
    out = []

    def check(cond, ok_msg, fail_msg):
        if cond:
            out.append(f'  PASS: {ok_msg}')
        else:
            errors.append(fail_msg)
            out.append(f'  FAIL: {fail_msg}')

    out.append(f'variant boot verification: expected={args.variant} '
               f'boot={bu} time={datetime.now().astimezone().isoformat(timespec="seconds")}')
    kexts = run("kextstat 2>/dev/null | grep com.tomheaven.AirportMtk7922").stdout.strip()
    check(bool(kexts), 'kext loaded: ' + kexts.splitlines()[0].strip(), 'kext not loaded')
    mtk_keys = sorted(p for p in props if p.startswith('Mtk'))
    out.append(f'  Mtk property count: {len(mtk_keys)}')
    out.append('  Mtk properties: ' + ', '.join(mtk_keys[:80]) +
               (' ...' if len(mtk_keys) > 80 else ''))

    build = props.get('MtkBuild', '')
    check(build == args.variant,
          f'MtkBuild={build} matches expected {args.variant}',
          f'MtkBuild={build!r}, expected {args.variant!r}')
    check(props.get('MtkHwType') == 'MT7922', 'MtkHwType=MT7922',
          f'MtkHwType={props.get("MtkHwType")!r}')
    check(props.get('MtkHwProbe') == 'ok', 'MtkHwProbe=ok',
          f'MtkHwProbe={props.get("MtkHwProbe")!r}')
    check(props.get('MtkFw') == 'ok', 'MtkFw=ok', f'MtkFw={props.get("MtkFw")!r}')
    check(bool(hw_mac) and props.get('MtkMac', '').lower() == hw_mac,
          f'MtkMac={props.get("MtkMac")} matches Wi-Fi hardware port',
          f'MtkMac={props.get("MtkMac")!r} vs hardware port {hw_mac!r}')
    check(props.get('MtkStaState') == 'RUN', 'MtkStaState=RUN',
          f'MtkStaState={props.get("MtkStaState")!r}')
    wpa = props.get('MtkWpa', '')
    check(all(tok in wpa for tok in ('pair=1', 'group=1', 'port=1')),
          f'MtkWpa link authorized: {wpa}', f'MtkWpa not authorized: {wpa!r}')
    check(bool(ip), f'en3 IPv4={ip}', f'en3 has no IPv4 address')
    ping_ok, ping_summary, ping_raw = ping_gateway()
    check(ping_ok, f'ping gateway: {ping_summary}', f'ping gateway failed: {ping_summary}')
    if args.curl:
        cok, cout = curl_test()
        check(cok, f'curl data path: {cout}', f'curl failed: {cout}')

    if args.variant == 'debug':
        missing = [k for k in DEBUG_REQUIRED if k not in props]
        check(not missing, 'all required debug properties present',
              f'debug properties missing: {missing}')
        check(len(mtk_keys) >= 100, f'full diagnostic surface ({len(mtk_keys)} Mtk props)',
              f'too few Mtk props for Debug: {len(mtk_keys)}')
        check('txlat[' in props.get('MtkTiming', ''), 'MtkTiming populated',
              'MtkTiming not populated')
        check('rx[' in props.get('MtkRing', ''), 'MtkRing populated',
              'MtkRing not populated')
        check(bool(props.get('MtkEvtLog')), 'MtkEvtLog populated',
              'MtkEvtLog empty/missing')
        check(bool(props.get('MtkWclDbg')), 'MtkWclDbg populated',
              'MtkWclDbg empty/missing')
        awdl_extra = [k for k in mtk_keys if k.startswith(('MtkAwdl', 'MtkMt7925'))]
        check(bool(awdl_extra), f'AWDL/MT7925 diagnostic props present ({len(awdl_extra)})',
              'AWDL/MT7925 diagnostic props missing')
    else:
        missing = [k for k in ('MtkBuild', 'MtkInterface', 'MtkHwType', 'MtkHwProbe',
                               'MtkFw', 'MtkMac', 'MtkStaState', 'MtkWpa')
                   if k not in props]
        check(not missing, 'essential Release properties present',
              f'essential Release properties missing: {missing}')
        extra = [k for k in mtk_keys if k not in ALLOWLIST]
        check(not extra, f'only allowlisted Release properties published ({len(mtk_keys)})',
              f'unexpected Release properties: {extra}')
        forb = [k for k in mtk_keys if k in RELEASE_FORBIDDEN or
                any(k.startswith(pfx) for pfx in DEBUG_PREFIXES)]
        check(not forb, 'no debug-only properties in Release',
              f'debug-only properties present in Release: {forb}')
        check(len(mtk_keys) <= len(ALLOWLIST),
              f'minimal Release property count ({len(mtk_keys)} <= {len(ALLOWLIST)})',
              f'Release property count {len(mtk_keys)} > {len(ALLOWLIST)}')
        check(bool(re.search(r'rx_err=0\b', wpa)),
              'MtkWpa compact format reports rx_err=0',
              f'MtkWpa compact format unexpected: {wpa!r}')

    panic_path, panic_mtime = newest_panic_mtime()
    if panic_path and panic_mtime >= be:
        errors.append(f'new panic report after boot: {panic_path}')
        out.append(f'  FAIL: new panic report after boot: {panic_path}')
    else:
        out.append(f'  PASS: no new panic report after boot (latest={panic_path or "none"})')

    ok = not errors
    out.append(f'  ifconfig: {run(f"ifconfig {IFACE} | head -n 5").stdout.strip().splitlines()[:3]}')
    out.append('RESULT: ' + ('PASS' if ok else 'FAIL'))
    text = '\n'.join(out) + '\n'
    os.makedirs(OUT_DIR, exist_ok=True)
    ts = datetime.now().strftime('%Y%m%d-%H%M%S')
    path = os.path.join(OUT_DIR, f'{args.variant}-{bu[:8]}-{ts}.txt')
    with open(path, 'w') as f:
        f.write(text)
    print(text)
    print('saved:', path)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
