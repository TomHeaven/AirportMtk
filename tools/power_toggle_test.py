#!/usr/bin/env python3
"""Power-toggle en3 and measure reconnect to WPA port=1 (driver event log safe).

Uses the monotonic timestamp of the newest `PORT 1` event in MtkEvtLog instead of
counting `PORT 1` occurrences: the driver's 192-entry event ring wraps on busy
boots, so a raw count comparison can falsely time out even though the link
recovered (observed 2026-12-26).

Usage:
  python3 -I tools/power_toggle_test.py --dry-run
  python3 -I tools/power_toggle_test.py [--cycles N] [--off-delay 3] [--timeout 90]
"""
import argparse
import re
import subprocess
import sys
import time


def run(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                          errors='replace')


def ioreg_props(names):
    out = {}
    r = run("ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null")
    for line in r.stdout.splitlines():
        m = re.search(r'"([A-Za-z0-9_]+)"\s*=\s*(.*)$', line)
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        if names is None or k in names:
            if v.startswith('"') and v.endswith('"'):
                v = v[1:-1]
            out[k] = v
    return out


def event_lines(log):
    return [x for x in log.split('|') if x]


def last_port1_ts(log):
    ts = -1
    for ln in event_lines(log):
        m = re.match(r'(\d+)\s+PORT 1\b', ln.strip())
        if m:
            ts = max(ts, int(m.group(1)))
    return ts


def last_event_ts(log):
    ts = -1
    for ln in event_lines(log):
        m = re.match(r'(\d+)\s', ln.strip())
        if m:
            ts = max(ts, int(m.group(1)))
    return ts


def parse_wpa(s):
    d = {}
    for kv in s.split():
        if '=' in kv:
            k, v = kv.split('=', 1)
            d[k] = v
    return d


def new_events_since(log, baseline_ts):
    out = []
    for ln in event_lines(log):
        m = re.match(r'(\d+)\s', ln.strip())
        if m and int(m.group(1)) > baseline_ts:
            out.append(ln.strip())
    return out


def status(baseline_port1_ts):
    p = ioreg_props(['MtkStaState', 'MtkWpa', 'MtkEvtLog', 'MtkBss', 'MtkScanAsync'])
    log = p.get('MtkEvtLog', '')
    wpa = parse_wpa(p.get('MtkWpa', ''))
    return {
        'state': p.get('MtkStaState', '?'),
        'port': wpa.get('port', '0'),
        'eapol_tx': int(wpa.get('eapol_tx', '0') or 0),
        'bss': p.get('MtkBss', ''),
        'scan': p.get('MtkScanAsync', ''),
        'log': log,
        'port1_ts': last_port1_ts(log),
        'last_ts': last_event_ts(log),
        'new_port1': last_port1_ts(log) > baseline_port1_ts,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cycles', type=int, default=1)
    ap.add_argument('--off-delay', type=float, default=3.0)
    ap.add_argument('--timeout', type=float, default=90.0)
    ap.add_argument('--dry-run', action='store_true')
    args = ap.parse_args()

    st = status(-1)
    print('baseline: state=%s port=%s eapol_tx=%d last_ts=%d port1_ts=%d'
          % (st['state'], st['port'], st['eapol_tx'], st['last_ts'], st['port1_ts']))
    if args.dry_run:
        print('events=%d bss=%s' % (len(event_lines(st['log'])), st['bss'][:80]))
        print('scan=%s' % st['scan'])
        return 0

    for cyc in range(1, args.cycles + 1):
        base = status(-1)
        base_port1 = base['port1_ts']
        base_eapol = base['eapol_tx']
        base_ts = base['last_ts']
        t0 = time.time()
        run('networksetup -setairportpower en3 off')
        time.sleep(args.off_delay)
        run('networksetup -setairportpower en3 on')
        t_on = time.time()
        done = None
        last = None
        while time.time() - t_on < args.timeout:
            last = status(base_port1)
            if last['new_port1'] and last['state'] == 'RUN' and last['port'] == '1':
                done = time.time()
                break
            time.sleep(0.25)
        if done is None:
            print('cycle %d: TIMEOUT %.1fs (state=%s port=%s port1_ts=%d base=%d)'
                  % (cyc, time.time() - t_on, last['state'], last['port'],
                     last['port1_ts'], base_port1))
            for ln in new_events_since(last['log'], base_ts)[-30:]:
                print('  ' + ln)
            return 2
        print('cycle %d: PORT1 after on %.2fs, after off %.2fs, eapol_tx %d->%d'
              % (cyc, done - t_on, done - t0, base_eapol, last['eapol_tx']))
        ev = new_events_since(last['log'], base_ts)
        for ln in ev[-40:]:
            print('  ' + ln)
        print('  bss=%s' % last['bss'][:160])
        print('  scan=%s' % last['scan'])
        print('  wpa=%s' % ioreg_props(['MtkWpa']).get('MtkWpa', ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
