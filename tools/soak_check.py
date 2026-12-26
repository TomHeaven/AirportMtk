#!/usr/bin/env python3
"""Lightweight P9 soak probe for AirportMtk7922.

Samples the driver's ioreg properties (state/BSS/WPA/TCP counters/AWDL),
pings the gateway, optionally runs the CoreWLAN scan probe, prints a one-line
summary and appends it to .tmp/auto-loop/soak.log.  Keeps the previous sample
in .tmp/auto-loop/soak-state.json to report TCP bytes/gap/dup deltas.

Usage:
  python3 -I tools/soak_check.py [--scan] [--no-log] [--no-state]
"""
import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOOP = ROOT / '.tmp' / 'auto-loop'
SOAK_LOG = LOOP / 'soak.log'
STATE_FILE = LOOP / 'soak-state.json'


def run(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                          errors='replace')


def props():
    out = {}
    r = run("ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null")
    for line in r.stdout.splitlines():
        m = re.search(r'"([A-Za-z0-9_]+)"\s*=\s*(.*)$', line)
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        if v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        out[k] = v
    return out


def kv(s):
    d = {}
    for tok in s.split():
        if '=' in tok:
            k, v = tok.split('=', 1)
            d[k] = v
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--scan', action='store_true')
    ap.add_argument('--no-log', action='store_true')
    ap.add_argument('--no-state', action='store_true')
    ap.add_argument('--ping-count', type=int, default=3)
    args = ap.parse_args()

    p = props()
    state = p.get('MtkStaState', '?')
    bss_txt = p.get('MtkBss', '')
    bss = ''
    m = re.search(r'bssid=([0-9a-f:]+)', bss_txt)
    if m:
        bss = m.group(1)
    ch = ''
    m = re.search(r'cf1=(\d+)', bss_txt)
    if m:
        ch = m.group(1)
    rssi = ''
    m = re.search(r'rssi=(-?\d+)', p.get('MtkRssi', ''))
    if m:
        rssi = m.group(1)
    wpa = kv(p.get('MtkWpa', ''))
    port = wpa.get('port', '?')
    pair = wpa.get('pair', '?')
    group = wpa.get('group', '?')
    rxerr = wpa.get('rx_err', '?')
    eapol_tx = int(wpa.get('eapol_tx', '0') or 0)
    tcp = {'bytes': 0, 'gap': 0, 'dup': 0, 'tcp': 0}
    td = p.get('MtkTcpDiag', '')
    m = re.search(r'rx\[tcp=(\d+).*?bytes=(\d+).*?gap=(\d+).*?dup=(\d+)', td)
    if m:
        tcp = {'tcp': int(m.group(1)), 'bytes': int(m.group(2)),
               'gap': int(m.group(3)), 'dup': int(m.group(4))}
    awdl = p.get('MtkAwdlMIServiceRecordStatus', '?')
    slots = p.get('MtkAwdlSlots', '?')
    scan_async = p.get('MtkScanAsync', '')
    bgscan = p.get('MtkBgScan', '')

    gw = '10.67.1.1'
    r = run(f'ipconfig getoption en3 router 2>/dev/null')
    cand = r.stdout.strip()
    if re.match(r'^\d+\.\d+\.\d+\.\d+$', cand):
        gw = cand
    t0 = time.time()
    ping = run(f'ping -c {args.ping_count} -t 4 {gw} 2>/dev/null')
    loss = '?'
    avg = '?'
    m = re.search(r'(\d+) packets transmitted, (\d+) packets received.*?([\d.]+)% packet loss', ping.stdout, re.S)
    if m:
        loss = m.group(3)
    m = re.search(r'round-trip min/avg/max/stddev = [\d.]+/([\d.]+)/', ping.stdout)
    if m:
        avg = m.group(1)

    scan_count = None
    if args.scan:
        cw = ROOT / '.tmp' / 'cw_scan_en3'
        if cw.exists():
            r = run(str(cw) + ' 2>/dev/null')
            m = re.search(r'count=(\d+)', r.stdout)
            if m:
                scan_count = int(m.group(1))
            else:
                scan_count = -1

    # Deltas since previous sample (reset across reboots via kern.boottime).
    boot_sec = 0
    rb = run("sysctl -n kern.boottime 2>/dev/null")
    mb = re.search(r'sec = (\d+)', rb.stdout)
    if mb:
        boot_sec = int(mb.group(1))
    prev = None
    if STATE_FILE.exists() and not args.no_state:
        try:
            prev = json.loads(STATE_FILE.read_text())
        except Exception:
            prev = None
    if prev is not None and prev.get('boot') != boot_sec:
        prev = None
        boot_changed = True
    else:
        boot_changed = False
    if prev and prev.get('bytes') is not None:
        db = tcp['bytes'] - int(prev['bytes'])
        dg = tcp['gap'] - int(prev['gap'])
        dd = tcp['dup'] - int(prev['dup'])
        dt = time.strftime('%H:%M:%S', time.localtime(prev.get('ts', 0)))
        delta = 'delta[%s bytes=%+d gap=%+d dup=%+d]' % (dt, db, dg, dd)
    elif boot_changed:
        delta = 'delta[boot-reset]'
    else:
        delta = 'delta[none]'

    now = time.time()
    line = ('%s state=%s port=%s pair=%s group=%s rx_err=%s bss=%s cf1=%s rssi=%s '
            'eapol_tx=%d ping=%s%%/%sms gw=%s tcp[bytes=%d gap=%d dup=%d] %s '
            'awdl[%s slots=%s] scan[%s] bgscan[%s]'
            % (time.strftime('%F %T', time.localtime(now)), state, port, pair, group,
               rxerr, bss or '?', ch or '?', rssi or '?', eapol_tx, loss, avg, gw,
               tcp['bytes'], tcp['gap'], tcp['dup'], delta,
               ' '.join(awdl.split()[:4]), slots,
               ('count=%s' % scan_count) if scan_count is not None else 'off',
               ' '.join(bgscan.split()[:5])))
    print(line)
    if not args.no_log:
        LOOP.mkdir(parents=True, exist_ok=True)
        with SOAK_LOG.open('a') as f:
            f.write(line + '\n')
    if not args.no_state:
        LOOP.mkdir(parents=True, exist_ok=True)
        STATE_FILE.write_text(json.dumps({
            'ts': now, 'boot': boot_sec, 'bytes': tcp['bytes'],
            'gap': tcp['gap'], 'dup': tcp['dup'],
            'state': state, 'port': port,
        }))
    return 0


if __name__ == '__main__':
    sys.exit(main())
