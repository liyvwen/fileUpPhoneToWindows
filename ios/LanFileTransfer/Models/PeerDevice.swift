import Foundation
import Darwin

struct PeerDevice: Identifiable, Hashable, Decodable {
    let id: String
    let name: String
    let address: String
    let port: UInt16
    let platform: String

    enum CodingKeys: String, CodingKey {
        case id = "deviceId"
        case name
        case address
        case port = "tcpPort"
        case platform
    }

    var displayName: String {
        "\(name) (\(platform))\n\(address):\(port)"
    }
}

struct IncomingOffer: Identifiable {
    let id: UUID
    let connectionID: UUID
    let address: String
    let fileName: String
    let fileSize: Int64

    init(connectionID: UUID, address: String, fileName: String, fileSize: Int64) {
        self.id = connectionID
        self.connectionID = connectionID
        self.address = address
        self.fileName = fileName
        self.fileSize = fileSize
    }
}

enum TransferProtocol {
    static let discoveryPort: UInt16 = 8887
    static let windowsPort: UInt16 = 8888
    static let iosPort: UInt16 = 8889
    static let maximumFileSize: Int64 = 2 * 1024 * 1024 * 1024
    static let maximumLineSize = 4096

    static func jsonLine(_ object: [String: Any]) throws -> Data {
        var data = try JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
        data.append(0x0A)
        return data
    }

    enum LocalAddress {
        static var wifiIPv4: String {
            var firstAddress: UnsafeMutablePointer<ifaddrs>?
            guard getifaddrs(&firstAddress) == 0, let firstAddress else { return "未检测到" }
            defer { freeifaddrs(firstAddress) }

            var current: UnsafeMutablePointer<ifaddrs>? = firstAddress
            while let interface = current?.pointee {
                defer { current = interface.ifa_next }
                guard let namePointer = interface.ifa_name,
                      String(cString: namePointer) == "en0",
                      let address = interface.ifa_addr,
                      address.pointee.sa_family == UInt8(AF_INET) else {
                    continue
                }

                var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
                let result = getnameinfo(
                    address,
                    socklen_t(address.pointee.sa_len),
                    &host,
                    socklen_t(host.count),
                    nil,
                    0,
                    NI_NUMERICHOST
                )
                if result == 0 {
                    return String(cString: host)
                }
            }
            return "未检测到，请连接 Wi-Fi"
        }
    }

    static func isSafeFileName(_ name: String) -> Bool {
        guard !name.isEmpty, name != ".", name != "..", name.count <= 255,
              !name.hasSuffix("."), !name.hasSuffix(" ") else {
            return false
        }
        return name.unicodeScalars.allSatisfy { scalar in
            scalar.value >= 32 && !"/\\<>:\"|?*".unicodeScalars.contains(scalar)
        }
    }

    static func formatBytes(_ value: Int64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        return formatter.string(fromByteCount: value)
    }
}
