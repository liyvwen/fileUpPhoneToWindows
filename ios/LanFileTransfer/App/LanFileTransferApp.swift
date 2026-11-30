import SwiftUI

@main
struct LanFileTransferApp: App {
    @StateObject private var transferManager = TransferManager()

    var body: some Scene {
        WindowGroup {
            ContentView()
                .environmentObject(transferManager)
        }
    }
}
