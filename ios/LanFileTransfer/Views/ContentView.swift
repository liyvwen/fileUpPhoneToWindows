import SwiftUI
import UniformTypeIdentifiers

struct ContentView: View {
    @EnvironmentObject private var transferManager: TransferManager
    @Environment(\.scenePhase) private var scenePhase
    @State private var selectedDeviceID: String?
    @State private var manualAddress = ""
    @State private var showingFilePicker = false
    @State private var showingError = false

    private var selectedDevice: PeerDevice? {
        transferManager.devices.first { $0.id == selectedDeviceID }
    }

    var body: some View {
        NavigationView {
            Form {
                Section {
                    Text("本机 IPv4：\(TransferProtocol.LocalAddress.wifiIPv4)")
                        .font(.footnote)
                    HStack {
                        Circle()
                            .fill(transferManager.isListening ? Color.green : Color.gray)
                            .frame(width: 10, height: 10)
                        Text(transferManager.isListening
                             ? "接收监听中（App 需保持前台）"
                             : "接收服务未启动")
                    }
                    Text(transferManager.status)
                        .font(.footnote)
                        .foregroundColor(.secondary)
                    Button(transferManager.isListening ? "停止接收" : "启动接收与发现") {
                        transferManager.isListening ? transferManager.stop() : transferManager.start()
                    }
                    if transferManager.isListening {
                        Button("立即广播发现设备") {
                            transferManager.refreshDiscovery()
                        }
                    }
                } header: {
                    Text("本机")
                } footer: {
                    Text("iOS 进入后台后可能暂停监听；首版请保持此 App 在前台接收文件。")
                }

                Section("在线设备") {
                    if transferManager.devices.isEmpty {
                        Text("暂无设备。确认双方连接同一 Wi-Fi，或手动输入电脑 IP。")
                            .foregroundColor(.secondary)
                    } else {
                        ForEach(transferManager.devices) { device in
                            Button {
                                selectedDeviceID = device.id
                                manualAddress = device.address
                            } label: {
                                HStack {
                                    VStack(alignment: .leading, spacing: 4) {
                                        Text(device.name).foregroundColor(.primary)
                                        Text("\(device.address):\(device.port) · \(device.platform)")
                                            .font(.caption)
                                            .foregroundColor(.secondary)
                                    }
                                    Spacer()
                                    if selectedDeviceID == device.id {
                                        Image(systemName: "checkmark.circle.fill")
                                            .foregroundColor(.accentColor)
                                    }
                                }
                            }
                            .buttonStyle(.plain)
                        }
                    }
                }

                Section("发送文件到电脑") {
                    TextField("电脑 IPv4，例如 192.168.1.10", text: $manualAddress)
                        .keyboardType(.numbersAndPunctuation)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    Button(transferManager.isSending ? "正在发送…" : "选择文件并发送") {
                        showingFilePicker = true
                    }
                    .disabled(transferManager.isSending || effectiveAddress.isEmpty)
                    if transferManager.isSending {
                        ProgressView(value: transferManager.progress)
                        Button("取消发送", role: .destructive) {
                            transferManager.cancelSending()
                        }
                    }
                }

                Section("接收文件") {
                    Text("接收的文件保存在 App 的“文件”目录。每个文件都需要确认。")
                        .font(.footnote)
                        .foregroundColor(.secondary)
                }
            }
            .navigationTitle("局域网文件互传")
            .fileImporter(
                isPresented: $showingFilePicker,
                allowedContentTypes: [.item],
                allowsMultipleSelection: false,
                onCompletion: handleFileSelection
            )
            .confirmationDialog(
                "收到文件",
                isPresented: Binding(
                    get: { transferManager.incomingOffer != nil },
                    set: { isPresented in
                        if !isPresented, let offer = transferManager.incomingOffer {
                            transferManager.decideIncoming(connectionID: offer.connectionID, accept: false)
                        }
                    }
                ),
                titleVisibility: .visible,
                presenting: transferManager.incomingOffer
            ) { offer in
                Button("拒绝", role: .cancel) {
                    transferManager.decideIncoming(connectionID: offer.connectionID, accept: false)
                }
                Button("接收") {
                    transferManager.decideIncoming(connectionID: offer.connectionID, accept: true)
                }
            } message: { offer in
                Text("来自 \(offer.address) 的文件：\n\(offer.fileName)\n大小：\(TransferProtocol.formatBytes(offer.fileSize))")
            }
            .alert("传输提示", isPresented: $showingError) {
                Button("好", role: .cancel) { transferManager.errorMessage = nil }
            } message: {
                Text(transferManager.errorMessage ?? "")
            }
            .onChange(of: transferManager.errorMessage) { message in
                showingError = message != nil
            }
            .onChange(of: scenePhase) { phase in
                if phase == .background {
                    transferManager.stop()
                }
            }
        }
        .navigationViewStyle(.stack)
    }

    private var effectiveAddress: String {
        let value = manualAddress.trimmingCharacters(in: .whitespacesAndNewlines)
        return Self.isIPv4(value) ? value : ""
    }

    private func handleFileSelection(_ result: Result<[URL], Error>) {
        switch result {
        case .success(let urls):
            guard let url = urls.first, !effectiveAddress.isEmpty else { return }
            let port = selectedDevice?.address == effectiveAddress
                ? (selectedDevice?.port ?? TransferProtocol.windowsPort)
                : TransferProtocol.windowsPort
            transferManager.sendFile(at: url, to: effectiveAddress, port: port)
        case .failure(let error):
            transferManager.errorMessage = "选择文件失败：\(error.localizedDescription)"
        }
    }

    private static func isIPv4(_ value: String) -> Bool {
        let components = value.split(separator: ".", omittingEmptySubsequences: false)
        return components.count == 4 && components.allSatisfy {
            guard !$0.isEmpty, $0.allSatisfy(\.isNumber), let number = Int($0) else { return false }
            return (0...255).contains(number)
        }
    }
}
