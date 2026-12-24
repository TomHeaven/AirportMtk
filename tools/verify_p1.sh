#!/bin/sh
# P1 验收脚本：注入 AirportMtk7922.kext 并重启后运行。
# 只读检查，不修改系统。用法: sh tools/verify_p1.sh
echo "===== 1. 已加载 kext ====="
kextstat 2>/dev/null | grep -E 'com\.tomheaven\.AirportMtk7922|com\.zxystd\.AirportItlwm' || echo "(未找到相关 kext)"

echo
echo "===== 2. IORegistry: MtkPCIEDeviceWrapper / AirportMtk7922 ====="
ioreg -l -w0 -p IOService | grep -E 'MtkPCIEDeviceWrapper|AirportMtk7922' | grep -E '^\s*\+-o|\+-o ' | head -10
echo "-- IOClass 属性 --"
ioreg -r -c AirportMtk7922 -l -w0 2>/dev/null | grep -E '"(IOClass|IOModel|IOVendor|built-in)"' | head -8

echo
echo "===== 3. 硬件端口（期望看到第二个 Wi-Fi 接口，通常是 en2） ====="
networksetup -listallhardwareports 2>/dev/null | grep -A3 -E 'Hardware Port: (Wi-Fi|Ethernet)' | head -30

echo
echo "===== 4. 内核日志（最近 10 分钟，MT7922 / net80211 / panic） ====="
log show --last 10m --style compact --predicate 'process == "kernel"' 2>/dev/null \
    | grep -E 'MT7922|AirportMtk7922|net80211 attached|ieee80211_ifattach|MtkMwx|panic' | tail -40 \
    || echo "(log show 无输出；可用: dmesg | grep -iE \"MT7922|AirportMtk7922|ieee80211\")"

echo
echo "===== 5. 失败迹象检查 ====="
if kextstat 2>/dev/null | grep -q 'com\.tomheaven\.AirportMtk7922'; then
    echo "OK: AirportMtk7922 已加载"
else
    echo "FAIL: AirportMtk7922 未加载 —— 检查 EFI/OC/config.plist 的 Kernel->Add 与 EFI/OC/Kexts/ 下的文件"
fi
if kextstat 2>/dev/null | grep -q 'com\.zxystd\.AirportItlwm'; then
    echo "OK: AirportItlwm (Intel en1) 仍已加载"
else
    echo "WARN: AirportItlwm 未加载，确认 Intel 网卡是否仍可用"
fi
