#!/usr/bin/env python3
"""p11_collect.py — collect P11 startup/reconnect evidence for the current boot.

Saves raw snapshots and unified-log extracts under .tmp/p11/<bootsessionuuid>/ and
prints a compact timeline (boot-relative seconds) for Intel (ForbiddenItlwm) vs
MTK (AirportMtk7922) comparison.  Read-only; no sudo needed.
"""
import os
import re
import subprocess
import sys
import time

PROJECT = '/Volumes/Data/driver-dev/wifi'
OUT_BASE = os.path.join(PROJECT, '.tmp', 'p11')


def run(cmd, timeout=30):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                              errors='replace', timeout=timeout)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(cmd, 124, '', 'timeout')


def save_cmd(path, cmd, timeout=30):
    r = run(cmd, timeout=timeout)
    with open(path, 'w') as f:
        f.write(r.stdout)
        if r.stderr:
            f.write('\n--- stderr ---\n' + r.stderr)
    return r


def log_show(path, start, pred, timeout=180):
    cmd = ("/usr/bin/log show --start %s --style compact --predicate %s "
           "2>/dev/null" % (shq(start), shq(pred)))
    try:
        with open(path, 'w') as f:
            subprocess.run(cmd, shell=True, stdout=f, stderr=subprocess.DEVNULL,
                           timeout=timeout)
        return True
    except subprocess.TimeoutExpired:
        return False


def shq(s):
    return "'" + s.replace("'", "'\\''") + "'"


def parse_ts(line):
    m = re.match(r'^(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d+)', line)
    if not m:
        return None
    try:
        return time.mktime(time.strptime(m.group(1), '%Y-%m-%d %H:%M:%S.%f'))
    except ValueError:
        return None


def rel(ts, boot_epoch):
    if ts is None:
        return 't+?'
    return 't+%.1fs' % (ts - boot_epoch)


def main():
    be_r = run('sysctl -n kern.boottime')
    m = re.search(r'sec = (\d+)', be_r.stdout)
    boot_epoch = int(m.group(1)) if m else int(time.time())
    boot_str = time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(boot_epoch))
    boot_uuid = run('sysctl -n kern.bootsessionuuid').stdout.strip() or 'unknown'
    outdir = os.path.join(OUT_BASE, boot_uuid)
    os.makedirs(outdir, exist_ok=True)

    # --- snapshots ---
    save_cmd(os.path.join(outdir, 'ioreg-mtk.txt'),
             "ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null", 30)
    save_cmd(os.path.join(outdir, 'ioreg-intel.txt'),
             "ioreg -r -c AirportItlwm -l -w0 2>/dev/null", 30)
    save_cmd(os.path.join(outdir, 'ioreg-80211.txt'),
             "ioreg -r -c IO80211Interface -l -w0 2>/dev/null", 30)
    save_cmd(os.path.join(outdir, 'ioreg-wrappers.txt'),
             "ioreg -r -c IOPCIEDeviceWrapper -l -w0 2>/dev/null; "
             "ioreg -r -c MtkPCIEDeviceWrapper -l -w0 2>/dev/null", 30)
    save_cmd(os.path.join(outdir, 'airport.txt'),
             "/usr/sbin/system_profiler SPAirPortDataType 2>/dev/null", 60)
    meta = []
    meta.append('date: ' + run("date '+%Y-%m-%d %H:%M:%S %z'").stdout.strip())
    meta.append('boot_epoch: %d (%s)' % (boot_epoch, boot_str))
    meta.append('bootsessionuuid: ' + boot_uuid)
    meta.append('uname: ' + run('uname -a').stdout.strip())
    meta.append('sw_vers: %s (%s)' % (
        run('sw_vers -productVersion').stdout.strip(),
        run('sw_vers -buildVersion').stdout.strip()))
    meta.append('\n=== kextstat ===\n' + run(
        "kextstat 2>/dev/null | grep -Ei 'AirportMtk7922|AirportItlwm|Forbidden|itlwm|IO80211'").stdout)
    meta.append('\n=== networksetup -listallhardwareports ===\n' +
                run('/usr/sbin/networksetup -listallhardwareports 2>&1').stdout)
    meta.append('\n=== ifconfig -a ===\n' + run('ifconfig -a 2>/dev/null').stdout)
    meta.append('\n=== route default ===\n' + run('/sbin/route -n get default 2>&1').stdout)
    meta.append('\n=== scutil --nwi ===\n' + run('/usr/sbin/scutil --nwi 2>&1').stdout)
    devs = run("ifconfig -l 2>/dev/null").stdout.split()
    for d in devs:
        if re.match(r'^en\d+$', d):
            meta.append('\n=== ipconfig getsummary %s ===\n' % d +
                        run('/usr/sbin/ipconfig getsummary %s 2>&1' % d, 15).stdout)
    with open(os.path.join(outdir, 'meta.txt'), 'w') as f:
        f.write('\n'.join(meta))

    # --- logs ---
    kernel_ok = log_show(os.path.join(outdir, 'kernel.log'), boot_str,
                         'process == "kernel"', 240)
    ap_pred = ('process == "airportd" AND ('
               'eventMessage CONTAINS "Successfully associated" OR '
               'eventMessage CONTAINS "Will associate" OR '
               'eventMessage CONTAINS "Join SUCCEEDED" OR '
               'eventMessage CONTAINS "Join FAILED" OR '
               'eventMessage CONTAINS "Joining network" OR '
               'eventMessage CONTAINS "Association failed" OR '
               'eventMessage CONTAINS "Disassociate succeeded" OR '
               'eventMessage CONTAINS "[DISASSOC]" OR '
               'eventMessage CONTAINS "Disassociating" OR '
               'eventMessage CONTAINS "DHCP airport_changed" OR '
               'eventMessage CONTAINS "Will use private MAC" OR '
               'eventMessage CONTAINS "link session started" OR '
               'eventMessage CONTAINS "handleDeauth" OR '
               'eventMessage CONTAINS "deauth" OR '
               'eventMessage CONTAINS "Disassoc")')
    ap_ok = log_show(os.path.join(outdir, 'airportd.log'), boot_str, ap_pred, 180)
    dhcp_ok = log_show(os.path.join(outdir, 'dhcp.log'), boot_str,
                       'process == "IPConfiguration" OR process == "bootpd"', 120)
    wifid_ok = log_show(os.path.join(outdir, 'wifid.log'), boot_str,
                        'process == "wifid"', 120)

    # --- parse ---
    summary = []
    summary.append('P11 boot evidence  boot=%s  boot_time=%s  logs: kernel=%s airportd=%s dhcp=%s wifid=%s' % (
        boot_uuid, boot_str, kernel_ok, ap_ok, dhcp_ok, wifid_ok))
    summary.append('dir: ' + outdir)

    # hardware ports
    summary.append('\n=== hardware ports ===')
    hp = run('/usr/sbin/networksetup -listallhardwareports 2>/dev/null').stdout
    for block in hp.split('\n\n'):
        if 'Wi-Fi' in block or 'AirPort' in block or 'Wireless' in block:
            summary.append(block.strip())

    # MTK props of interest
    mtk = run("ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null").stdout
    summary.append('\n=== MTK key properties ===')
    for line in mtk.splitlines():
        mm = re.search(r'"([A-Za-z0-9_]+)"\s*=\s*(.*)$', line)
        if mm and mm.group(1).startswith('Mtk'):
            k = mm.group(1)
            if k in ('MtkBuild', 'MtkHwType', 'MtkFw', 'MtkMac', 'MtkStaState',
                     'MtkWpa', 'MtkInterface') or k in (
                         'MtkEvtLog', 'MtkDeauth', 'MtkWclDbg', 'MtkTiming',
                         'MtkNewState', 'MtkBss', 'MtkRssi', 'MtkRxFrames'):
                v = mm.group(2).strip()
                summary.append('  %s = %s' % (k, v[:1500]))

    # kernel: deauth/disassoc
    kpath = os.path.join(outdir, 'kernel.log')
    klines = open(kpath, errors='replace').read().splitlines() if os.path.exists(kpath) else []
    deauth = []
    key_kernel = []
    for ln in klines:
        ts = parse_ts(ln)
        if 'handleDeauthDisassoc' in ln:
            mm = re.search(r'handleDeauthDisassoc@\d+: Reason: ([^,]+),\s+IEEE reason = (\d+), addr = ([0-9a-fA-F:]+)', ln)
            if mm:
                deauth.append((ts, mm.group(1).strip(), int(mm.group(2)), mm.group(3).lower(), ln))
            else:
                deauth.append((ts, '?', -1, '?', ln))
            key_kernel.append(ln)
        elif any(tok in ln for tok in (
                'handleDisassoc', 'AirPort: Link', 'setLinkStateInternal',
                'channel changed', '[wcl]', 'ForbiddenItlwm', 'AirportItlwm',
                'AirportMtk7922', 'MtkMwx', 'MT7922', 'eapol', 'EAPOL',
                'Assoc: ', 'IEEE reason')):
            key_kernel.append(ln)

    summary.append('\n=== handleDeauthDisassoc (kernel) ===')
    summary.append('total: %d' % len(deauth))
    from collections import Counter
    cnt = Counter((r, ieee, addr) for _, r, ieee, addr, _ in deauth)
    for (r, ieee, addr), n in cnt.most_common():
        summary.append('  count=%d reason=%s ieee=%d addr=%s' % (n, r, ieee, addr))
    for ts, r, ieee, addr, ln in deauth:
        summary.append('  %s  reason=%s ieee=%d addr=%s' % (rel(ts, boot_epoch), r, ieee, addr))

    summary.append('\n=== kernel key lines (first 400) ===')
    for ln in key_kernel[:400]:
        summary.append('  ' + ln[:600])

    # airportd parse
    apath = os.path.join(outdir, 'airportd.log')
    alines = open(apath, errors='replace').read().splitlines() if os.path.exists(apath) else []
    summary.append('\n=== airportd timeline (%d lines) ===' % len(alines))
    for ln in alines:
        if ln.startswith('Timestamp'):
            continue
        ts = parse_ts(ln)
        summary.append('  %s  %s' % (rel(ts, boot_epoch), ln[:700]))

    # dhcp / wifid key
    for name, path in (('IPConfiguration/bootpd', os.path.join(outdir, 'dhcp.log')),
                       ('wifid', os.path.join(outdir, 'wifid.log'))):
        if not os.path.exists(path):
            continue
        ls = open(path, errors='replace').read().splitlines()
        summary.append('\n=== %s (%d lines) ===' % (name, len(ls)))
        picked = [l for l in ls if re.search(
            r'en\d|DHCP|BOUND|lease|Lease|assoc|Assoc|SSID|BSSID|deauth|link',
            l, re.I)]
        for ln in picked[:200]:
            summary.append('  %s  %s' % (rel(parse_ts(ln), boot_epoch), ln[:500]))

    out = os.path.join(outdir, 'summary.txt')
    with open(out, 'w') as f:
        f.write('\n'.join(summary) + '\n')
    print('\n'.join(summary[:400]))
    print('\n[full summary: %s]' % out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
