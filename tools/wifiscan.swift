import CoreWLAN
import Foundation

let c = CWWiFiClient.shared()
let def = c.interface()
print("default interface():", def?.interfaceName ?? "nil")
for i in c.interfaces() ?? [] {
    let name = i.interfaceName ?? "?"
    print("=== \(name) power=\(i.powerOn()) ===")
    do {
        let nets: Set<CWNetwork> = try i.scanForNetworks(withSSID: nil)
        print("count=\(nets.count)")
        let arr: [CWNetwork] = nets.sorted { (a: CWNetwork, b: CWNetwork) -> Bool in
            return (a.ssid ?? "") < (b.ssid ?? "")
        }
        for n in arr.prefix(40) {
            let ch = n.wlanChannel?.channelNumber ?? 0
            let band = n.wlanChannel?.channelBand.rawValue ?? 0
            print(String(format: "  ssid=%@ bssid=%@ rssi=%d ch=%d band=%d",
                         n.ssid ?? "(nil)", n.bssid ?? "?", n.rssiValue, ch, band))
        }
    } catch {
        print("scan error: \(error)")
    }
}
