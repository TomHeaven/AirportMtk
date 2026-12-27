#!/usr/bin/env python3
"""Pre-shutdown clean-leave ACK + next-boot stale-round experiment helper.

Subcommands:
  snapshot            capture relevant ioreg props + en3 state
  trigger             send MTLV marker on en3, confirm SHUTDOWN leave ACK via
                      MtkEvtLog/MtkLeaveTx, save pre-shutdown evidence
  post                wait for next-boot association, collect stale-round
                      counters and boot timeline, save post-boot evidence
"""
import argparse
import os
import re
import socket
import struct
import subprocess
import sys
import time
from datetime import datetime

PROJECT = '/Volumes/Data/driver-dev/wifi'
EXP_DIR = os.path.join(PROJECT, '.tmp', 'experiment')
IFACE = 'en3'
MARKER = b'MTLV1'
DST_IP = '10.67.1.1'
DST_PORT = 9999

KEYS = [
    'MtkEvtLog', 'MtkLeaveTx', 'MtkWclDbg', 'MtkDeauth', 'MtkRxMgmt',
    'MtkStaState', 'MtkWpa', 'MtkNewState', 'MtkStaUpd', 'MtkBss',
    'MtkScanAsync', 'MtkTx', 'MtkRxFrames', 'MtkHwType', 'MtkMac',
    'MtkCountry', 'MtkPmSuspend', 'MtkPmWake', 'MtkBssWtbl',
]


def run(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                          errors='replace')


def now_iso():
    return datetime.now().astimezone().isoformat(timespec='milliseconds')


def boot_info():
    out = {}
    r = run("sysctl -n kern.bootsessionuuid")
    out['boot_uuid'] = r.stdout.strip()
    r = run("sysctl -n kern.boottime")
    m = re.search(r'sec = (\d+)', r.stdout)
    out['boot_epoch'] = int(m.group(1)) if m else 0
    out['now_epoch'] = int(time.time())
    return out


def ioreg_props():
    out = {}
    r = run("ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null")
    for line in r.stdout.splitlines():
        m = re.search(r'"([A-Za-z0-9_]+)"\s*=\s*(.*)$', line)
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        if v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        if k in KEYS or k.startswith('Mtk'):
            out[k] = v
    return out


def iface_info():
    r = run(f"ifconfig {IFACE} 2>/dev/null")
    info = {'raw': r.stdout.strip()}
    m = re.search(r'inet (\d+\.\d+\.\d+\.\d+)', r.stdout)
    info['ipv4'] = m.group(1) if m else ''
    info['up'] = 'UP' in r.stdout.split('\n')[0] if r.stdout else False
    m = re.search(r'ether ([0-9a-f:]+)', r.stdout)
    info['mac'] = m.group(1) if m else ''
    return info


def snapshot_text(label):
    b = boot_info()
    p = ioreg_props()
    ic = iface_info()
    lines = [
        f'===== leave experiment snapshot ({label}) =====',
        f'time: {now_iso()}',
        f'boot_uuid: {b["boot_uuid"]}',
        f'boot_epoch: {b["boot_epoch"]} ({datetime.fromtimestamp(b["boot_epoch"]).astimezone().isoformat() if b["boot_epoch"] else "?"})',
        f'uptime_s: {b["now_epoch"] - b["boot_epoch"] if b["boot_epoch"] else -1}',
        f'iface {IFACE}: up={ic["up"]} ipv4={ic["ipv4"]} mac={ic["mac"]}',
        '--- ioreg props ---',
    ]
    for k in KEYS:
        if k in p:
            lines.append(f'{k} = {p[k]}')
    lines.append('--- ifconfig ---')
    lines.append(ic['raw'])
    return '\n'.join(lines) + '\n', b, p, ic


def save(name, text):
    os.makedirs(EXP_DIR, exist_ok=True)
    path = os.path.join(EXP_DIR, name)
    with open(path, 'w') as f:
        f.write(text)
    return path


def parse_events(log):
    return [x.strip() for x in log.split('|') if x.strip()]


def parse_leave_events(log, since_marker=True):
    ev = parse_events(log)
    start = 0
    if since_marker:
        idx = -1
        for i, e in enumerate(ev):
            if 'MTLV req' in e:
                idx = i
        if idx >= 0:
            start = idx
    return ev[start:]


LEAVE_RE = re.compile(
    r'SHUTDOWN (dis2?|dea2?)\s+mgmt\+(\d+)\s+fail\+(\d+)\s+err\+(\d+)\s+'
    r'txs\+(\d+)/(\d+)\s+dma=(\d)\s+(\d+)ms')


def eval_ack(ev):
    found = {}
    for e in ev:
        m = LEAVE_RE.search(e)
        if not m:
            continue
        tag = m.group(1)
        rec = {
            'tag': tag,
            'mgmt': int(m.group(2)),
            'fail': int(m.group(3)),
            'err': int(m.group(4)),
            'txs': int(m.group(5)),
            'want': int(m.group(6)),
            'dma': int(m.group(7)),
            'ms': int(m.group(8)),
            'raw': e,
        }
        # Keep the first passing attempt for each frame kind (dis/dis2,
        # dea/dea2); otherwise keep the first attempt.
        base = 'dis' if tag.startswith('dis') else 'dea'
        good = (rec['mgmt'] >= 1 and rec['fail'] == 0 and rec['err'] == 0 and
                rec['txs'] >= 1 and rec['dma'] == 1)
        prev = found.get(base)
        if prev is None:
            found[base] = rec
        elif not (prev['mgmt'] >= 1 and prev['fail'] == 0 and
                  prev['err'] == 0 and prev['txs'] >= 1 and prev['dma'] == 1) and good:
            found[base] = rec
    return found


def cmd_snapshot(args):
    text, _, p, _ = snapshot_text(args.label)
    print(text)
    return 0


def cmd_trigger(args):
    pre_text, b, p, ic = snapshot_text('pre-trigger')
    ev_before = p.get('MtkEvtLog', '')
    leave_before = p.get('MtkLeaveTx', '')
    state = p.get('MtkStaState', '')
    wpa = p.get('MtkWpa', '')
    print(f'pre: boot={b["boot_uuid"]} state={state} leaveTx="{leave_before}"')
    print(f'pre: en3 up={ic["up"]} ipv4={ic["ipv4"]}')
    if state != 'RUN':
        print('ERROR: MtkStaState is not RUN', file=sys.stderr)
        return 2
    if not ic['ipv4']:
        print('ERROR: en3 has no IPv4 address', file=sys.stderr)
        return 2
    if 'port=1' not in wpa:
        print('ERROR: WPA port is not authorized', file=sys.stderr)
        return 2

    ifindex = socket.if_nametoindex(IFACE)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.setsockopt(socket.IPPROTO_IP, 25, ifindex)  # IP_BOUND_IF (macOS)
        s.bind((ic['ipv4'], 0))
        sent = 0
        t_tx = time.time()
        while sent < 3:
            s.sendto(MARKER, (DST_IP, DST_PORT))
            sent += 1
            # Wait briefly for the marker to appear in MtkEvtLog.
            deadline = time.time() + 0.5
            seen = False
            while time.time() < deadline:
                cur = ioreg_props().get('MtkEvtLog', '')
                if cur.count('MTLV req') > ev_before.count('MTLV req'):
                    seen = True
                    break
                time.sleep(0.02)
            if seen:
                break
            time.sleep(0.1)
    finally:
        s.close()

    # Wait for leave TXS confirmation events.
    t_end = time.time() + args.timeout
    p_after = {}
    ack = {}
    while time.time() < t_end:
        p_after = ioreg_props()
        ev = parse_leave_events(p_after.get('MtkEvtLog', ''))
        ack = eval_ack(ev)
        if 'dis' in ack and 'dea' in ack:
            # wait a tiny bit to let MtkLeaveTx settle on final tag
            time.sleep(0.05)
            p_after = ioreg_props()
            break
        time.sleep(0.02)

    ev = parse_leave_events(p_after.get('MtkEvtLog', ''))
    ack = eval_ack(ev)
    marker_count = p_after.get('MtkEvtLog', '').count('MTLV req') - ev_before.count('MTLV req')
    leave_after = p_after.get('MtkLeaveTx', '')
    dt_ms = int((time.time() - t_tx) * 1000)

    post_text, _, _, ic2 = snapshot_text('post-trigger')
    timeline = [
        '',
        '===== trigger result =====',
        f'marker_payload: {MARKER.decode()} dst={DST_IP}:{DST_PORT} ifindex={ifindex} sent={sent}',
        f'marker_seen_new_count: {marker_count}',
        f'trigger_to_result_ms: {dt_ms}',
        f'MtkLeaveTx_before: {leave_before}',
        f'MtkLeaveTx_after: {leave_after}',
        f'en3_after: up={ic2["up"]} ipv4={ic2["ipv4"]}',
        'new events after MTLV req:',
    ] + [f'  {e}' for e in ev]

    ok = True
    for kind in ('dis', 'dea'):
        r = ack.get(kind)
        good = bool(r and r['mgmt'] >= 1 and r['fail'] == 0 and r['err'] == 0
                    and r['txs'] >= 1 and r['dma'] == 1)
        timeline.append(f'ACK {kind}: {"PASS" if good else "FAIL"} {r["raw"] if r else "missing"}')
        if not good:
            ok = False

    ts = datetime.now().strftime('%Y%m%d-%H%M%S')
    path = save(f'pre-{b["boot_uuid"][:8]}-{ts}.txt',
                pre_text + '\n' + post_text + '\n'.join(timeline) + '\n')
    print('\n'.join(timeline))
    print(f'saved: {path}')
    if marker_count <= 0:
        print('FAIL: MTLV marker not observed in driver TX path', file=sys.stderr)
        return 2
    if not ok:
        print('FAIL: leave ACK not confirmed', file=sys.stderr)
        return 3
    print('TRIGGER_ACK_CONFIRMED')
    return 0


def fmt_offset(ts_str, boot_epoch):
    try:
        t = datetime.strptime(ts_str, '%Y-%m-%d %H:%M:%S.%f').astimezone()
    except Exception:
        try:
            t = datetime.strptime(ts_str, '%Y-%m-%d %H:%M:%S').astimezone()
        except Exception:
            return '?'
    return f'+{t.timestamp() - boot_epoch:.3f}s' if boot_epoch else '?'


def airportd_timeline(boot_epoch):
    start = datetime.fromtimestamp(max(0, boot_epoch - 2)).strftime('%Y-%m-%d %H:%M:%S')
    end = datetime.fromtimestamp(time.time() + 1).strftime('%Y-%m-%d %H:%M:%S')
    pred = ('process == "airportd" AND (eventMessage CONTAINS "Successfully associated" '
            'OR eventMessage CONTAINS "Disassociate succeeded" '
            'OR eventMessage CONTAINS "Link ACTIVE" '
            'OR eventMessage CONTAINS "Link DOWN" '
            'OR eventMessage CONTAINS "BOUND")')
    r = run(f"/usr/bin/log show --start '{start}' --end '{end}' --style compact "
            f"--predicate '{pred}' 2>/dev/null")
    lines = []
    for ln in r.stdout.splitlines():
        if 'Successfully associated' in ln or 'Disassociate succeeded' in ln \
           or 'Link ACTIVE' in ln or 'Link DOWN' in ln or 'BOUND' in ln:
            ts = ln[:23].strip()
            off = fmt_offset(ts, boot_epoch) if ts.startswith('2026-') else '?'
            keep = ln.split('] ', 1)[-1]
            lines.append(f'{ts} ({off}) {keep}')
    # DHCP BOUND lines come from configd, query separately (narrow, short window).
    pred2 = 'process == "configd" AND eventMessage CONTAINS "BOUND"'
    r2 = run(f"/usr/bin/log show --start '{start}' --end '{end}' --style compact "
             f"--predicate '{pred2}' 2>/dev/null")
    for ln in r2.stdout.splitlines():
        if 'en3' in ln and 'BOUND' in ln:
            ts = ln[:23].strip()
            off = fmt_offset(ts, boot_epoch) if ts.startswith('2026-') else '?'
            keep = ln.split('] ', 1)[-1]
            lines.append(f'{ts} ({off}) {keep}')
    return lines


def parse_prop_fields(s):
    d = {}
    for tok in s.split():
        if '=' in tok:
            k, v = tok.split('=', 1)
            d[k] = v
    return d


def newest_raw_for_boot(boot_epoch, boot_uuid):
    try:
        names = os.listdir(os.path.join(PROJECT, '.tmp', 'p1-auto'))
    except OSError:
        return None, ''
    cand = []
    for n in names:
        if not n.startswith('raw-') or not n.endswith('.txt'):
            continue
        p = os.path.join(PROJECT, '.tmp', 'p1-auto', n)
        try:
            st = os.stat(p)
        except OSError:
            continue
        if st.st_mtime >= boot_epoch - 600:
            cand.append((st.st_mtime, p))
    cand.sort(reverse=True)
    for _, p in cand:
        try:
            txt = open(p, errors='replace').read()
        except OSError:
            continue
        if boot_uuid and boot_uuid in txt:
            return p, txt
    return None, ''


def cmd_post(args):
    deadline = time.time() + args.wait
    last = {}
    while True:
        p = ioreg_props()
        last = p
        wpa = p.get('MtkWpa', '')
        st = p.get('MtkStaState', '')
        ip = iface_info()['ipv4']
        if st == 'RUN' and 'port=1' in wpa and ip:
            # Keep monitoring a few seconds to ensure it is the surviving link.
            time.sleep(args.settle)
            p2 = ioreg_props()
            if p2.get('MtkStaState') == 'RUN' and 'port=1' in p2.get('MtkWpa', ''):
                last = p2
                break
        if time.time() >= deadline:
            break
        time.sleep(0.5)

    text, b, p, ic = snapshot_text('post-boot')
    connected = (p.get('MtkStaState') == 'RUN' and
                 'port=1' in p.get('MtkWpa', '') and bool(ic['ipv4']))

    raw_path, raw_txt = newest_raw_for_boot(b['boot_epoch'], b['boot_uuid'])
    early_ev = ''
    if raw_txt:
        m = re.search(r'"MtkEvtLog" = "([^"]*)"', raw_txt)
        if m:
            early_ev = m.group(1)
    ev = parse_events(p.get('MtkEvtLog', ''))
    ev_early = parse_events(early_ev) if early_ev else []
    combined = ev_early if len(ev_early) >= len(ev) else ev
    def count(tok):
        return sum(1 for e in combined if tok in e)

    deauth = parse_prop_fields(p.get('MtkDeauth', ''))
    wcldbg = parse_prop_fields(p.get('MtkWclDbg', ''))
    newstate = parse_prop_fields(p.get('MtkNewState', ''))
    staupd = parse_prop_fields(p.get('MtkStaUpd', ''))

    lines = [
        f'connected: {connected}',
        f'state: {p.get("MtkStaState", "")} wpa: {p.get("MtkWpa", "")}',
        f'en3: up={ic["up"]} ipv4={ic["ipv4"]} mac={ic["mac"]}',
        f'MtkDeauth: {p.get("MtkDeauth", "")}',
        f'MtkRxMgmt: {p.get("MtkRxMgmt", "")}',
        f'MtkWclDbg: {p.get("MtkWclDbg", "")}',
        f'MtkNewState: {p.get("MtkNewState", "")}',
        f'MtkStaUpd: {p.get("MtkStaUpd", "")}',
        f'MtkBss: {p.get("MtkBss", "")}',
        f'MtkLeaveTx: {p.get("MtkLeaveTx", "")}',
        f'MtkEvtLog_tail_events: {len(ev)}',
        f'MtkEvtLog_early_source: {raw_path or "none"} ({len(ev_early)} events)',
        f'counts_early: WCLd_r2={count("WCLd r=2")} DEA={count("DEA n=")} '
        f'DEARUN={count("DEARUN")} WCLjoin={count("WCLjoin")} '
        f'WCLassoc={count("WCLassoc")} PORT1={count("PORT 1")} '
        f'EAPOLrx={count("EAPOL rx k1")} WCLleave={count("WCLleave dis")}',
        '--- early events ---',
    ] + [f'  {e}' for e in ev_early] + [
        '--- current events tail ---',
    ] + [f'  {e}' for e in ev[-40:]] + [
        '--- airportd/configd timeline ---',
    ] + airportd_timeline(b['boot_epoch'])

    ts = datetime.now().strftime('%Y%m%d-%H%M%S')
    out = text + '\n'.join(lines) + '\n'
    path = save(f'post-{b["boot_uuid"][:8]}-{ts}.txt', out)
    print('\n'.join(lines[:13]))
    print(f'saved: {path}')
    return 0 if connected else 1


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('snapshot')
    s.add_argument('--label', default='snapshot')
    s.set_defaults(func=cmd_snapshot)
    s = sub.add_parser('trigger')
    s.add_argument('--timeout', type=float, default=3.0)
    s.set_defaults(func=cmd_trigger)
    s = sub.add_parser('post')
    s.add_argument('--wait', type=float, default=180.0)
    s.add_argument('--settle', type=float, default=3.0)
    s.set_defaults(func=cmd_post)
    args = ap.parse_args()
    sys.exit(args.func(args))


if __name__ == '__main__':
    main()
