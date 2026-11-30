# iOS 客户端

SwiftUI iOS 项目位于 `LanFileTransfer.xcodeproj`。最低部署版本为 iOS 15。

## 构建

必须使用 macOS 和 Xcode。Windows 可以编辑源码，但不能执行 iOS SDK 编译、签名或部署。

1. 在 Mac 上打开 `LanFileTransfer.xcodeproj`。
2. 在 Signing & Capabilities 中设置自己的 Bundle Identifier 和 Team。
3. 选择 iPhone 真机或模拟器进行构建。
4. 首次访问局域网时，在系统弹窗中允许“本地网络”访问。

## 功能与限制

- TCP 8889 前台接收、TCP 8888 发送。
- UDP 8887 发送/接收设备公告；若 iOS 广播受本地网络或签名能力限制，使用手动 IPv4 发送。
- 显示 Wi-Fi 网卡（`en0`）的本机 IPv4。
- 接收文件写入 App Documents，并可在“文件”App 中查看。
- 每个入站文件都由用户确认；单文件上限 2 GiB。
- iOS 进入后台时停止接收监听；回到前台后需重新启动接收。

部分 iOS 版本/签名环境对 UDP 广播有额外限制。如果设备发现不可用，应继续使用手动 IP；如要在 App Store 版本启用广播，先确认 Apple 开发者签名是否具备所需 multicast networking entitlement，未经 Apple 批准不要自行伪造 entitlement。
