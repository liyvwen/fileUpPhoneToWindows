import Foundation
import Network
import Combine
import UIKit

final class TransferManager: ObservableObject {
    @Published private(set) var devices: [PeerDevice] = []
    @Published private(set) var isListening = false
    @Published private(set) var isDiscovering = false
    @Published private(set) var status = "接收服务未启动"
    @Published private(set) var progress: Double = 0
    @Published private(set) var isSending = false
    @Published var incomingOffer: IncomingOffer?
    @Published var errorMessage: String?

    private let queue = DispatchQueue(label: "lanfiletransfer.network")
    private let deviceID = UserDefaults.standard.string(forKey: "deviceID") ?? UUID().uuidString
    private var tcpListener: NWListener?
    private var udpListener: NWListener?
    private var announceTimer: DispatchSourceTimer?
    private var peersByID: [String: SeenDevice] = [:]
    private var inboundSessions: [UUID: InboundSession] = [:]
    private var outboundConnection: NWConnection?
    private var outboundFileHandle: FileHandle?
    private var isRunning = false
    private var sendingActive = false

    init() {
        if UserDefaults.standard.string(forKey: "deviceID") == nil {
            UserDefaults.standard.set(deviceID, forKey: "deviceID")
        }
    }

    func start() {
        queue.async { [weak self] in
            guard let self, !self.isRunning else { return }
            self.isRunning = true
            self.startTCPListener()
            self.startUDPDiscovery()
        }
    }

    func stop() {
        queue.async { [weak self] in
            guard let self else { return }
            self.isRunning = false
            self.sendingActive = false
            self.announceTimer?.cancel()
            self.announceTimer = nil
            self.tcpListener?.cancel()
            self.tcpListener = nil
            self.udpListener?.cancel()
            self.udpListener = nil
            self.outboundConnection?.cancel()
            self.outboundConnection = nil
            try? self.outboundFileHandle?.close()
            self.outboundFileHandle = nil
            Array(self.inboundSessions.values).forEach {
                self.close($0, error: "接收服务已停止", publish: false)
            }
            self.peersByID.removeAll()
            DispatchQueue.main.async {
                self.isListening = false
                self.isDiscovering = false
                self.devices = []
                self.incomingOffer = nil
                self.isSending = false
                self.progress = 0
                self.status = "接收服务已停止"
            }
        }
    }

    func refreshDiscovery() {
        queue.async { [weak self] in
            guard let self, self.isRunning else { return }
            self.sendAnnouncement()
        }
    }

    func decideIncoming(connectionID: UUID, accept: Bool) {
        queue.async { [weak self] in
            guard let self, let session = self.inboundSessions[connectionID],
                  session.waitingForDecision else { return }
            session.waitingForDecision = false
            if !accept {
                session.decisionTimeout?.cancel()
                self.sendLine(["type": "reject", "reason": "用户拒绝"], on: session.connection) {
                    session.connection.cancel()
                    self.inboundSessions.removeValue(forKey: connectionID)
                }
                DispatchQueue.main.async {
                    self.incomingOffer = nil
                    self.status = "已拒绝文件：\(session.fileName)"
                }
                return
            }

            do {
                session.decisionTimeout?.cancel()
                let directory = try self.documentsDirectory()
                let destination = self.uniqueDestination(in: directory, fileName: session.fileName)
                let temporary = directory.appendingPathComponent(".\(UUID().uuidString).part")
                guard FileManager.default.createFile(atPath: temporary.path, contents: nil) else {
                    throw TransferError.fileWriteFailed("无法创建临时文件")
                }
                session.destinationURL = destination
                session.temporaryURL = temporary
                session.fileHandle = try FileHandle(forWritingTo: temporary)
                session.state = .receiving
                DispatchQueue.main.async {
                    self.incomingOffer = nil
                    self.status = "正在接收：\(session.fileName)"
                    self.progress = session.fileSize == 0 ? 1 : 0
                }
                self.sendLine(["type": "accept"], on: session.connection) {
                    self.receiveFileData(session)
                }
            } catch {
                self.rejectAndClose(session, reason: error.localizedDescription)
            }
        }
    }

    func sendFile(at url: URL, to address: String, port: UInt16 = TransferProtocol.windowsPort) {
        queue.async { [weak self] in
            guard let self else { return }
            guard !self.sendingActive else {
                self.publishError("当前已有发送任务")
                return
            }
            guard Self.isIPv4Address(address) else {
                self.publishError("请输入有效的 IPv4 地址")
                return
            }
            guard url.startAccessingSecurityScopedResource() else {
                self.publishError("无法读取所选文件")
                return
            }
            defer { url.stopAccessingSecurityScopedResource() }

            do {
                let values = try url.resourceValues(forKeys: [.fileSizeKey, .nameKey, .isRegularFileKey])
                let fileSize = Int64(values.fileSize ?? -1)
                let fileName = values.name ?? url.lastPathComponent
                guard values.isRegularFile == true, TransferProtocol.isSafeFileName(fileName),
                      fileSize >= 0, fileSize <= TransferProtocol.maximumFileSize else {
                    throw TransferError.invalidFile("文件名或文件大小无效，单文件上限为 2 GiB")
                }
                let handle = try FileHandle(forReadingFrom: url)
                let host = NWEndpoint.Host(address)
                guard let endpointPort = NWEndpoint.Port(rawValue: port) else {
                    throw TransferError.invalidAddress
                }
                let connection = NWConnection(host: host, port: endpointPort, using: .tcp)
                self.outboundConnection = connection
                self.outboundFileHandle = handle
                self.sendingActive = true
                self.publishState(isSending: true, progress: 0, status: "正在连接 \(address):\(port)")
                self.startSending(connection: connection, fileHandle: handle,
                                  fileName: fileName, fileSize: fileSize)
            } catch {
                self.publishError(error.localizedDescription)
            }
        }
    }

    func cancelSending() {
        queue.async { [weak self] in
            guard let self, self.sendingActive else { return }
            self.outboundConnection?.cancel()
            self.outboundConnection = nil
            try? self.outboundFileHandle?.close()
            self.outboundFileHandle = nil
            self.sendingActive = false
            self.publishState(isSending: false, progress: 0, status: "发送已取消")
        }
    }

    private func startTCPListener() {
        do {
            let port = NWEndpoint.Port(rawValue: TransferProtocol.iosPort)!
            let listener = try NWListener(using: .tcp, on: port)
            listener.newConnectionHandler = { [weak self] connection in
                guard let self else {
                    connection.cancel()
                    return
                }
                connection.start(queue: self.queue)
                let session = InboundSession(connection: connection)
                self.inboundSessions[session.id] = session
                self.receiveHeader(session)
            }
            listener.stateUpdateHandler = { [weak self] state in
                guard let self else { return }
                switch state {
                case .ready:
                    DispatchQueue.main.async {
                        self.isListening = true
                        self.status = "接收监听中（TCP \(TransferProtocol.iosPort)，保持 App 前台）"
                    }
                case .failed(let error):
                    self.publishError("TCP 监听启动失败：\(error.localizedDescription)")
                    self.isRunning = false
                case .cancelled:
                    DispatchQueue.main.async { self.isListening = false }
                default:
                    break
                }
            }
            tcpListener = listener
            listener.start(queue: queue)
        } catch {
            publishError("无法启动 TCP 监听：\(error.localizedDescription)")
        }
    }

    private func startUDPDiscovery() {
        do {
            let port = NWEndpoint.Port(rawValue: TransferProtocol.discoveryPort)!
            let parameters = NWParameters.udp
            parameters.allowLocalEndpointReuse = true
            let listener = try NWListener(using: parameters, on: port)
            listener.newConnectionHandler = { [weak self] connection in
                guard let self else {
                    connection.cancel()
                    return
                }
                connection.start(queue: self.queue)
                self.receiveAnnouncement(on: connection)
            }
            listener.stateUpdateHandler = { [weak self] state in
                guard let self else { return }
                switch state {
                case .ready:
                    DispatchQueue.main.async {
                        self.isDiscovering = true
                        self.status = "设备发现已启动（UDP \(TransferProtocol.discoveryPort)）"
                    }
                case .failed(let error):
                    DispatchQueue.main.async {
                        self.isDiscovering = false
                        self.status = "UDP 自动发现不可用；仍可手动输入 IP（\(error.localizedDescription)）"
                    }
                default:
                    break
                }
            }
            udpListener = listener
            listener.start(queue: queue)
            let timer = DispatchSource.makeTimerSource(queue: queue)
            timer.schedule(deadline: .now(), repeating: .seconds(3))
            timer.setEventHandler { [weak self] in
                guard let self, self.isRunning else { return }
                self.sendAnnouncement()
                self.expireDevices()
            }
            announceTimer = timer
            timer.resume()
        } catch {
            DispatchQueue.main.async {
                self.status = "UDP 自动发现不可用；可手动输入 IP（\(error.localizedDescription)）"
            }
        }
    }

    private func sendAnnouncement() {
        guard let port = NWEndpoint.Port(rawValue: TransferProtocol.discoveryPort) else { return }
        let parameters = NWParameters.udp
        let connection = NWConnection(
            host: NWEndpoint.Host("255.255.255.255"),
            port: port,
            using: parameters
        )
        let payload: Data
        do {
            payload = try TransferProtocol.jsonLine([
                "type": "announce",
                "protocol": 1,
                "deviceId": deviceID,
                "name": UIDevice.current.name,
                "platform": "ios",
                "tcpPort": Int(TransferProtocol.iosPort)
            ])
        } catch {
            publishError("创建设备公告失败：\(error.localizedDescription)")
            return
        }
        connection.stateUpdateHandler = { state in
            if case .ready = state {
                connection.send(content: payload, completion: .contentProcessed { _ in
                    connection.cancel()
                })
            } else if case .failed = state {
                connection.cancel()
            }
        }
        connection.start(queue: queue)
    }

    private func receiveAnnouncement(on connection: NWConnection) {
        connection.receiveMessage { [weak self] data, _, _, error in
            guard let self else {
                connection.cancel()
                return
            }
            if let data, let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
               let id = object["deviceId"] as? String,
               let name = object["name"] as? String,
               let platform = object["platform"] as? String,
               let portNumber = object["tcpPort"] as? Int,
               case let .hostPort(host, _) = connection.endpoint {
                let address = host.debugDescription.trimmingCharacters(in: CharacterSet(charactersIn: "[]"))
                if object["type"] as? String == "announce",
                   object["protocol"] as? Int == 1,
                   id != self.deviceID, !name.isEmpty,
                   (1...65535).contains(portNumber), Self.isIPv4Address(address) {
                    let device = PeerDevice(id: id, name: name, address: address,
                                            port: UInt16(portNumber), platform: platform)
                    self.peersByID[id] = SeenDevice(device: device, lastSeen: Date())
                    self.publishDevices()
                }
            }
            if error == nil {
                self.receiveAnnouncement(on: connection)
            } else {
                connection.cancel()
            }
        }
    }

    private func expireDevices() {
        let expiry = Date().addingTimeInterval(-12)
        peersByID = peersByID.filter { $0.value.lastSeen >= expiry }
        publishDevices()
    }

    private func receiveHeader(_ session: InboundSession) {
        session.connection.receive(minimumIncompleteLength: 1, maximumLength: 4096) {
            [weak self, weak session] data, _, _, error in
            guard let self, let session, self.inboundSessions[session.id] != nil else { return }
            if let data { session.buffer.append(data) }
            if session.buffer.count > TransferProtocol.maximumLineSize {
                self.rejectAndClose(session, reason: "传输头超过 4096 字节")
                return
            }
            if let newline = session.buffer.firstIndex(of: 0x0A) {
                guard newline + 1 == session.buffer.count else {
                    self.rejectAndClose(session, reason: "用户确认前收到了文件数据")
                    return
                }
                let line = session.buffer[..<newline]
                do {
                    let object = try JSONSerialization.jsonObject(with: Data(line)) as? [String: Any]
                    guard let offer = object, offer["type"] as? String == "offer",
                          let fileName = offer["name"] as? String,
                          let size = offer["size"] as? Int64,
                          TransferProtocol.isSafeFileName(fileName),
                          size >= 0, size <= TransferProtocol.maximumFileSize else {
                        throw TransferError.invalidFile("文件信息无效或超过 2 GiB 限制")
                    }
                    session.fileName = fileName
                    session.fileSize = size
                    session.waitingForDecision = true
                    let timeout = DispatchWorkItem { [weak self, weak session] in
                        guard let self, let session, session.waitingForDecision else { return }
                        session.waitingForDecision = false
                        self.rejectAndClose(session, reason: "接收确认超时")
                    }
                    session.decisionTimeout = timeout
                    self.queue.asyncAfter(deadline: .now() + .seconds(120), execute: timeout)
                    let remoteAddress = self.remoteAddress(for: session.connection)
                    DispatchQueue.main.async {
                        self.incomingOffer = IncomingOffer(
                            connectionID: session.id,
                            address: remoteAddress,
                            fileName: fileName,
                            fileSize: size
                        )
                        self.status = "等待确认：\(fileName)"
                    }
                } catch {
                    self.rejectAndClose(session, reason: error.localizedDescription)
                }
                return
            }
            if let error {
                self.close(session, error: "读取文件请求失败：\(error.localizedDescription)")
            } else {
                self.receiveHeader(session)
            }
        }
    }

    private func receiveFileData(_ session: InboundSession) {
        if session.fileSize == 0 {
            finishIncoming(session)
            return
        }
        session.connection.receive(minimumIncompleteLength: 1, maximumLength: 64 * 1024) {
            [weak self, weak session] data, _, isComplete, error in
            guard let self, let session, self.inboundSessions[session.id] != nil else { return }
            if let data, !data.isEmpty {
                guard session.received + Int64(data.count) <= session.fileSize else {
                    self.close(session, error: "收到超过声明文件大小的数据")
                    return
                }
                do {
                    try session.fileHandle?.write(contentsOf: data)
                    session.received += Int64(data.count)
                    DispatchQueue.main.async {
                        self.progress = session.fileSize == 0 ? 1 :
                            Double(session.received) / Double(session.fileSize)
                    }
                } catch {
                    self.close(session, error: "写入文件失败：\(error.localizedDescription)")
                    return
                }
            }
            if session.received == session.fileSize {
                self.finishIncoming(session)
            } else if isComplete || error != nil {
                self.close(session, error: "连接中断，文件未接收完整")
            } else {
                self.receiveFileData(session)
            }
        }
    }

    private func finishIncoming(_ session: InboundSession) {
        do {
            try session.fileHandle?.synchronize()
            try session.fileHandle?.close()
            session.fileHandle = nil
            guard let temporary = session.temporaryURL,
                  let destination = session.destinationURL else {
                throw TransferError.fileWriteFailed("临时文件状态无效")
            }
            try FileManager.default.moveItem(at: temporary, to: destination)
            sendLine(["type": "done"], on: session.connection) {
                session.connection.cancel()
                self.inboundSessions.removeValue(forKey: session.id)
            }
            DispatchQueue.main.async {
                self.status = "接收完成：\(destination.lastPathComponent)"
                self.progress = 1
            }
        } catch {
            close(session, error: "保存文件失败：\(error.localizedDescription)")
        }
    }

    private func startSending(connection: NWConnection, fileHandle: FileHandle,
                              fileName: String, fileSize: Int64) {
        connection.stateUpdateHandler = { [weak self] state in
            guard let self else { return }
            switch state {
            case .ready:
                do {
                    let header = try TransferProtocol.jsonLine([
                        "type": "offer",
                        "name": fileName,
                        "size": fileSize
                    ])
                    connection.send(content: header, completion: .contentProcessed { error in
                        if let error { self.failSending(error.localizedDescription); return }
                        self.receiveSendDecision(connection: connection, fileHandle: fileHandle,
                                                 fileName: fileName, fileSize: fileSize,
                                                 responseBuffer: Data())
                    })
                } catch {
                    self.failSending(error.localizedDescription)
                }
            case .failed(let error):
                self.failSending(error.localizedDescription)
            default:
                break
            }
        }
        connection.start(queue: queue)
    }

    private func receiveSendDecision(connection: NWConnection, fileHandle: FileHandle,
                                     fileName: String, fileSize: Int64, responseBuffer: Data) {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 4096) {
            [weak self] data, _, _, error in
            guard let self else { return }
            if let error { self.failSending(error.localizedDescription); return }
            var buffer = responseBuffer
            if let data { buffer.append(data) }
            guard buffer.count <= TransferProtocol.maximumLineSize else {
                self.failSending("接收方响应超过 4096 字节")
                return
            }
            guard let newline = buffer.firstIndex(of: 0x0A) else {
                self.receiveSendDecision(connection: connection, fileHandle: fileHandle,
                                         fileName: fileName, fileSize: fileSize,
                                         responseBuffer: buffer)
                return
            }
            do {
                let response = try JSONSerialization.jsonObject(with: Data(buffer[..<newline])) as? [String: Any]
                guard let response else { throw TransferError.invalidResponse }
                if response["type"] as? String == "reject" {
                    throw TransferError.rejected(response["reason"] as? String ?? "接收方拒绝")
                }
                guard response["type"] as? String == "accept" else {
                    throw TransferError.invalidResponse
                }
                self.publishStatus("对方已确认，开始发送：\(fileName)")
                self.sendNextChunk(connection: connection, fileHandle: fileHandle,
                                   fileName: fileName, fileSize: fileSize, sent: 0)
            } catch {
                self.failSending(error.localizedDescription)
            }
        }
    }

    private func sendNextChunk(connection: NWConnection, fileHandle: FileHandle,
                               fileName: String, fileSize: Int64, sent: Int64) {
        if sent == fileSize {
            receiveSendCompletion(connection: connection, fileHandle: fileHandle,
                                  fileName: fileName, responseBuffer: Data())
            return
        }
        do {
            guard let chunk = try fileHandle.read(upToCount: 64 * 1024), !chunk.isEmpty else {
                throw TransferError.fileReadFailed
            }
            connection.send(content: chunk, completion: .contentProcessed { [weak self] error in
                guard let self else { return }
                if let error { self.failSending(error.localizedDescription); return }
                let newSent = sent + Int64(chunk.count)
                self.publishProgress(fileSize == 0 ? 1 : Double(newSent) / Double(fileSize))
                self.sendNextChunk(connection: connection, fileHandle: fileHandle,
                                   fileName: fileName, fileSize: fileSize, sent: newSent)
            })
        } catch {
            failSending(error.localizedDescription)
        }
    }

    private func receiveSendCompletion(connection: NWConnection, fileHandle: FileHandle,
                                       fileName: String, responseBuffer: Data) {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 4096) {
            [weak self] data, _, _, error in
            guard let self else { return }
            if let error { self.failSending(error.localizedDescription); return }
            var buffer = responseBuffer
            if let data { buffer.append(data) }
            guard buffer.count <= TransferProtocol.maximumLineSize else {
                self.failSending("接收方响应超过 4096 字节")
                return
            }
            guard let newline = buffer.firstIndex(of: 0x0A) else {
                self.receiveSendCompletion(connection: connection, fileHandle: fileHandle,
                                           fileName: fileName, responseBuffer: buffer)
                return
            }
            do {
                let response = try JSONSerialization.jsonObject(with: Data(buffer[..<newline])) as? [String: Any]
                guard response?["type"] as? String == "done" else {
                    throw TransferError.invalidResponse
                }
                try fileHandle.close()
                self.outboundFileHandle = nil
                self.outboundConnection = nil
                self.sendingActive = false
                connection.cancel()
                DispatchQueue.main.async {
                    self.isSending = false
                    self.progress = 1
                    self.status = "发送完成：\(fileName)"
                }
            } catch {
                self.failSending(error.localizedDescription)
            }
        }
    }

    private func sendLine(_ object: [String: Any], on connection: NWConnection,
                          completion: @escaping () -> Void) {
        do {
            let data = try TransferProtocol.jsonLine(object)
            connection.send(content: data, completion: .contentProcessed { [weak self] error in
                if let error {
                    guard let self else { return }
                    if let session = self.inboundSessions.values.first(where: { $0.connection === connection }) {
                        self.close(session, error: "发送协议响应失败：\(error.localizedDescription)")
                    } else {
                        self.close(connection, error: "发送协议响应失败：\(error.localizedDescription)")
                    }
                } else {
                    completion()
                }
            })
        } catch {
            close(connection, error: error.localizedDescription)
        }
    }

    private func rejectAndClose(_ session: InboundSession, reason: String) {
        sendLine(["type": "reject", "reason": reason], on: session.connection) {
            self.close(session, error: reason, publish: false)
        }
    }

    private func close(_ session: InboundSession, error: String, publish: Bool = true) {
        session.decisionTimeout?.cancel()
        try? session.fileHandle?.close()
        if let temporary = session.temporaryURL {
            try? FileManager.default.removeItem(at: temporary)
        }
        session.connection.cancel()
        inboundSessions.removeValue(forKey: session.id)
        if publish { publishError(error) }
    }

    private func close(_ connection: NWConnection, error: String) {
        connection.cancel()
        publishError(error)
    }

    private func failSending(_ message: String) {
        guard sendingActive else { return }
        outboundConnection?.cancel()
        outboundConnection = nil
        try? outboundFileHandle?.close()
        outboundFileHandle = nil
        sendingActive = false
        DispatchQueue.main.async {
            self.isSending = false
            self.progress = 0
            self.status = "发送失败：\(message)"
            self.errorMessage = message
        }
    }

    private func documentsDirectory() throws -> URL {
        try FileManager.default.url(for: .documentDirectory, in: .userDomainMask,
                                    appropriateFor: nil, create: true)
    }

    private func uniqueDestination(in directory: URL, fileName: String) -> URL {
        var candidate = directory.appendingPathComponent(fileName)
        guard FileManager.default.fileExists(atPath: candidate.path) else { return candidate }
        let url = URL(fileURLWithPath: fileName)
        let stem = url.deletingPathExtension().lastPathComponent
        let ext = url.pathExtension
        var index = 1
        repeat {
            let name = ext.isEmpty ? "\(stem) (\(index))" : "\(stem) (\(index)).\(ext)"
            candidate = directory.appendingPathComponent(name)
            index += 1
        } while FileManager.default.fileExists(atPath: candidate.path)
        return candidate
    }

    private func publishDevices() {
        let devices = peersByID.values.map(\.device).sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
        DispatchQueue.main.async { self.devices = devices }
    }

    private func publishState(isSending: Bool, progress: Double, status: String) {
        DispatchQueue.main.async {
            self.isSending = isSending
            self.progress = progress
            self.status = status
        }
    }

    private func publishStatus(_ message: String) {
        DispatchQueue.main.async { self.status = message }
    }

    private func publishProgress(_ value: Double) {
        DispatchQueue.main.async { self.progress = value }
    }

    private func publishError(_ message: String) {
        DispatchQueue.main.async {
            self.status = message
            self.errorMessage = message
        }
    }

    private static func isIPv4Address(_ address: String) -> Bool {
        let components = address.split(separator: ".", omittingEmptySubsequences: false)
        return components.count == 4 && components.allSatisfy {
            guard !$0.isEmpty, $0.allSatisfy(\.isNumber), let value = Int($0) else { return false }
            return (0...255).contains(value)
        }
    }

    private func remoteAddress(for connection: NWConnection) -> String {
        guard case let .hostPort(host, _) = connection.endpoint else {
            return "局域网设备"
        }
        return host.debugDescription
    }

    private struct SeenDevice {
        let device: PeerDevice
        let lastSeen: Date
    }

    private final class InboundSession {
        enum State { case awaitingHeader, receiving }
        let id = UUID()
        let connection: NWConnection
        var buffer = Data()
        var waitingForDecision = false
        var decisionTimeout: DispatchWorkItem?
        var state: State = .awaitingHeader
        var fileName = ""
        var fileSize: Int64 = 0
        var received: Int64 = 0
        var fileHandle: FileHandle?
        var temporaryURL: URL?
        var destinationURL: URL?

        init(connection: NWConnection) {
            self.connection = connection
        }
    }

    private enum TransferError: LocalizedError {
        case invalidAddress
        case invalidResponse
        case invalidFile(String)
        case rejected(String)
        case fileReadFailed
        case fileWriteFailed(String)

        var errorDescription: String? {
            switch self {
            case .invalidAddress: return "IP 地址无效"
            case .invalidResponse: return "接收方响应格式无效"
            case .invalidFile(let message): return message
            case .rejected(let message): return message
            case .fileReadFailed: return "读取文件失败"
            case .fileWriteFailed(let message): return message
            }
        }
    }
}
