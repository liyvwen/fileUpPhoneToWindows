# Wi-Fi 局域网文件互传：开发文档

## 1. 项目目标

开发一个只在同一 Wi-Fi/局域网内使用的文件互传工具，包含：

- **Windows 桌面端**：使用 Qt/C++，在 Qt Creator 中开发。
- **Android 手机端**：使用 Kotlin，在 Android Studio 中开发。
- **iPhone 端**：使用 Swift / SwiftUI，在 macOS 上通过 Xcode 构建和签名。
- **双向传输**：手机可以发送文件到电脑，电脑也可以发送文件到手机。
- **首版功能**：自动发现同一 Wi-Fi 内的设备，用户选择设备后发送单个文件；每个入站文件都由用户确认。
- **Android 后台接收**：应用切到后台或手机锁屏后，仍可通过前台服务维持接收；不要求用户划掉应用后或手机重启后自动恢复。
- **Android 最低版本**：Android 8.0（API 26）。

用户给出的工具目录：

- Qt Creator：`D:\soft\Qt\Tools\QtCreator\bin`
- Android Studio：`D:\Android\Android Studio\bin`

这两个目录是 IDE 的安装位置，不一定是 Qt SDK、Android SDK 或编译器的实际位置。应在 IDE 的配置页面确认已安装并选中相应 SDK、编译器和设备。

## 2. 推荐技术方案

使用 UDP 广播发现设备，使用 TCP 传输文件：

| 端 | 技术 | 端口 | 用途 |
|---|---|---:|---|
| Windows | Qt 5.15.2 / C++ / `QTcpServer` | TCP 8888 | 接收手机发来的文件 |
| Android | Kotlin / `ServerSocket` | TCP 8889 | 接收电脑发来的文件 |
| iOS | Swift / Network.framework | TCP 8889 | 接收电脑发来的文件 |
| 各端 | Qt `QUdpSocket` / Android `DatagramSocket` / iOS `Network.framework` | UDP 8887 | 广播和发现局域网设备 |

设备发现只交换设备名称、传输端口和协议版本等信息；实际传输仍由发送方连接接收方的 TCP 端口完成。发现到设备不等于接受文件：每个入站文件仍须由用户确认。无需中继服务器，也不需要在路由器上做端口映射。

自动发现要求两台设备处于允许设备互访的同一局域网；访客网络隔离、客户端隔离或路由器禁用广播时可能无法发现，此时界面应显示清楚的排查提示。首版不做跨网段发现。

**开发与系统限制：** iOS App 可在 Windows 上编辑源码，但正式构建、签名和安装到 iPhone 必须使用 macOS/Xcode（本地 Mac 或远程 Mac）。iOS App 进入后台后通常会被挂起，不能像 Android 前台服务一样保证持续运行通用 TCP 接收服务；首版 iOS 接收要求 App 保持前台。iOS 对本地网络访问和 UDP 广播有系统隐私/能力限制，必须声明本地网络用途并在真机验证；保留手动输入 IP 的方式，若广播不可用可在后续改为跨平台 Bonjour 发现。

### 2.1 设备发现约定

- 各端在 UDP 8887 接收公告；应用/接收服务运行时，每 3 秒向当前 IPv4 网卡的子网广播地址发送一次 JSON 公告。
- 公告字段至少包括 `type`（`announce`）、协议版本、进程内设备 ID、显示名称和 TCP 传输端口；不要广播文件名、文件内容或其他敏感信息。
- 设备列表按设备 ID 去重；连续 12 秒未收到公告则将设备标记为离线或移出在线列表。
- `deviceId` 仅用于列表去重，不是身份认证。开始 TCP 传输后仍需校验协议和数据，并由接收用户确认文件。
- 有多个网络接口时，对各个可用的非回环 IPv4 接口分别广播；界面显示接收服务状态和发现状态。不要依赖跨网段广播。

## 3. 开发环境准备

### 3.1 Windows / Qt

1. 从 `D:\soft\Qt\Tools\QtCreator\bin` 启动 Qt Creator。
2. 在 Qt Creator 的 Kits 设置中确认已安装并配置：
   - Qt 5.15.2 桌面版（通常为 MinGW 64-bit 或 MSVC 64-bit）。
   - 与所选 Qt 版本匹配的编译器和调试器。
3. 在 Qt Creator 中打开仓库根目录的 `CMakeLists.txt`。Qt 桌面端代码集中在 `desktop/`，窗口布局可通过 `desktop/MainWindow.ui` 在 Qt Designer 中编辑；Android 工程单独放在 `android/`。
4. 确认 Windows 防火墙允许该程序在**专用网络**上接收 TCP 连接和 UDP 8887 广播。

根目录 `CMakeLists.txt` 通过 `add_subdirectory(desktop)` 加入电脑端工程；`desktop/CMakeLists.txt` 配置 Qt 5.15.2 目标：

```cmake
find_package(Qt5 5.15.2 REQUIRED COMPONENTS Widgets Network)
add_executable(LanFileTransfer main.cpp MainWindow.cpp MainWindow.ui
    DeviceDiscovery.cpp TransferServer.cpp TransferClient.cpp)
target_link_libraries(LanFileTransfer PRIVATE Qt5::Widgets Qt5::Network)
```

### 3.2 Android

1. 从 `D:\Android\Android Studio\bin` 启动 Android Studio。
2. 通过 SDK Manager 安装 Android SDK Platform、Platform-Tools 和构建工具。
3. 在仓库的 `android/` 目录打开已创建的 Kotlin Android Studio 项目；UI 使用传统 Views/XML。
4. 最低 Android 版本建议 API 26（Android 8.0），并在实体手机上验证。
5. 手机上打开开发者选项和 USB 调试，以便通过 Android Studio 部署调试。

Android 最小权限配置（`AndroidManifest.xml`）：

```xml
<uses-permission android:name="android.permission.INTERNET" />
<uses-permission android:name="android.permission.ACCESS_NETWORK_STATE" />
```

局域网 TCP/UDP 通信使用 `INTERNET` 权限；不要请求与首版无关的定位、通讯录等权限。Android 9 及以上默认允许明文 TCP socket 通信，不需要为本方案启用明文 HTTP。

由于接收服务需要在应用切到后台或手机锁屏时继续运行，应由用户在应用内启动 Android 前台服务，并显示持续通知和“停止接收”入口。按实际 `targetSdk` 配置 Android 8.0+ 通知渠道、较新 Android 版本要求的前台服务类型/权限，以及 Android 13+ 通知权限行为；在支持的系统版本和实体手机上验证。用户强行停止应用、划掉任务导致服务被系统终止或设备重启后的自动恢复不属于首版保证范围。

### 3.3 iPhone / iOS

1. 准备一台可用的 Mac，安装与目标 iOS SDK 兼容的 Xcode；在 Apple Developer 账号中配置 iOS 签名。即使在 Windows 写代码，也需要 Mac/Xcode 完成编译、签名、真机运行和归档。
2. 在 Mac 上打开仓库现有的 `ios/LanFileTransfer.xcodeproj`；部署目标为 iOS 15，并在真实 iPhone 上测试。
3. TCP 使用 Apple `Network.framework`（`NWConnection` / `NWListener`）；文件选择使用 `UIDocumentPickerViewController`，接收文件通过系统文件接口写入用户选择的位置或 App Documents。
4. 在 `Info.plist` 配置 `NSLocalNetworkUsageDescription`，说明 App 需要在本地 Wi-Fi 发现并连接电脑。若采用 UDP 广播/组播，确认开发签名具备所需网络能力；如系统或签名限制广播，首版用手动 IPv4 连接兜底，后续评估 Bonjour（`NWBrowser` / `NWListener`）并同步调整 Windows/Android 的发现协议。
5. iOS 接收端 `NWListener` 仅在 App 活跃时作为首版保证范围。App 进入后台后不承诺维持监听；不要承诺像 Android 前台服务那样锁屏持续接收。发送文件可由用户在 App 前台发起。
6. 在 Xcode 通过 `Signing & Capabilities` 配置 Bundle ID 和签名 Team；运行到已信任的 iPhone。Windows 环境不能直接完成 Xcode 构建或 iOS 签名。

首版 iOS 只需请求本地网络访问，不要为了普通局域网 TCP/UDP 互传添加与需求无关的定位、蓝牙或照片库权限。通过系统文件选择器取得文件 URL，遵循 security-scoped URL 的访问/释放规则；不要假设选中文件总在 App 容器内。

## 4. 应用界面

各端提供以下基本界面元素：

1. 本机 IPv4 地址和监听状态（运行中/未运行）。
2. 同一局域网内已发现的设备列表及刷新状态。
3. “选择文件并发送”按钮。
4. 接收文件保存目录或目录选择入口。
5. 传输队列：文件名、方向、进度、状态和错误原因。
6. 接收确认：显示文件名与大小，用户确认后才开始写入。
7. 取消传输按钮。
8. Android 接收服务的启动/停止控制和常驻通知；iOS 显示前台监听状态，并提示切到后台会暂停接收。

Android 通过系统文件选择器打开待发送文件（Storage Access Framework）；接收目录通过 `ACTION_OPEN_DOCUMENT_TREE` 由用户选择。不要依赖已废弃的广泛存储权限。Windows 使用 `QFileDialog` 选择文件和保存目录。

## 5. 通信协议

### 5.1 连接及消息格式

每次传输建立一条 TCP 连接，仅传一个文件。连接成功后，发送方先发送一行 UTF-8 JSON（以 `\n` 结束），接收方回复一行 JSON；确认接受后再传文件原始字节。

请求示例：

```json
{"type":"offer","name":"photo.jpg","size":123456}
```

接收方接受：

```json
{"type":"accept"}
```

接收方拒绝：

```json
{"type":"reject","reason":"用户拒绝"}
```

接收方将声明大小的文件字节全部写入并成功提交后，向发送方回复完成消息：

```json
{"type":"done"}
```

出错时可发送：

```json
{"type":"error","message":"磁盘空间不足"}
```

JSON 行限制为最多 4096 字节。接收方必须验证 `type`、文件名和 `size`，不得仅凭对方声明的大小就分配同等大小的内存。文件内容以固定大小缓冲区流式读写，建议每块 64 KiB 至 256 KiB。

### 5.2 接收状态流程

1. 监听端接受连接。
2. 读取一行 JSON，设置连接和首包超时。
3. 验证协议类型、文件名和文件大小上限。
4. 在 UI 显示待接收文件并等待用户确认。
5. 用户接受后发送 `accept`，拒绝则发送 `reject` 并关闭连接。
6. 循环读取字节并写入临时文件，更新进度；不能假设一次 `read()` 就能读满请求的数据。
7. 实际接收字节数达到声明大小后，刷新并关闭文件，再将临时文件改名为最终文件名。
8. 接收方提交文件后回复 `done` 并关闭连接。连接提前断开或写入失败时删除未完成的临时文件，并向 UI 显示错误。

### 5.3 安全和健壮性

- 只监听当前局域网需要的端口；界面显示监听状态。
- 文件名仅保留基础名称，拒绝路径分隔符、`.`/`..` 等路径穿越输入；目标路径必须始终位于用户选定目录内。
- 先设置明确的最大文件大小（首版例如 2 GiB），并检查可用磁盘空间；超限时拒收。
- 使用唯一临时文件名，传输成功后再原子式改名，避免覆盖已有文件。
- 默认要求用户确认每个入站文件。不要静默接收或自动执行接收文件。
- 文件名冲突时提示用户选择覆盖、另存为或取消。
- 纯 TCP 首版不加密。仅用于可信任的家庭/办公网络；不要在公共 Wi-Fi 上传输敏感文件。若后续要跨不可信网络使用，应增加经过验证的 TLS 和设备身份确认。
- 设置空闲超时、连接超时和取消处理，避免客户端无限等待。

## 6. Windows Qt 端实现拆分

建议目录：

```text
desktop/
  CMakeLists.txt
  main.cpp
  MainWindow.h
  MainWindow.cpp
  MainWindow.ui
  TransferServer.h
  TransferServer.cpp
  TransferClient.h
  TransferClient.cpp
  DeviceDiscovery.h
  DeviceDiscovery.cpp
android/
  README.md
```

- `MainWindow.ui`：Qt Designer 界面布局；`MainWindow.cpp` 负责信号连接、文件选择、进度展示和用户确认。
- `TransferServer`：用 `QTcpServer` 监听 `AnyIPv4:8888`，为每个连接创建传输会话。
- `TransferClient`：连接手机 IP 的 8889 端口，发送 offer，等待 accept 后流式发送文件。
- `DeviceDiscovery`：通过 `QUdpSocket` 在 UDP 8887 按发现约定广播本机设备信息，并监听同端口收集 Android 设备公告；过滤本机地址和重复设备，给公告设置过期时间。
- `QTcpSocket`、`QFile` 和 UI 更新需采用异步方式，避免在 UI 线程执行阻塞式网络读写。
- 使用 `readyRead` 累积数据并按协议状态解析；TCP 是字节流，JSON 行和文件数据可能分多次到达，也可能在一次回调中同时到达。
- 关闭窗口时停止监听并清理活动连接；用户取消时关闭对应 socket 并删除未完成文件。
- 设备公告仅作为地址发现信息，不应被视为可信身份或授权。不要在 UDP 广播中发送文件内容或敏感信息。

Windows 查本机 IPv4 地址：在命令提示符执行 `ipconfig`，选当前 Wi-Fi 网卡的 IPv4 地址；不要使用 `127.0.0.1` 作为另一台设备的目标地址。

## 7. Android Kotlin 端实现拆分

建议使用以下组件：

- `MainActivity`：显示已发现设备、选择文件、显示任务和接收确认。
- `TransferServerService`：用户启动的前台服务，在后台线程持有 `ServerSocket(8889)` 并处理入站文件；向界面提供运行状态和停止控制。
- `TransferClient`：使用 `Socket` 连接 Windows 的 8888 端口，发送选中的文件。
- `DeviceDiscovery`：用 `DatagramSocket` 按发现约定在 UDP 8887 接收设备公告并广播本机信息；处理网络切换、重复公告和设备超时。仅在实际使用 Wi-Fi 多播且设备测试证明确有需要时申请 `WifiManager.MulticastLock`，并在不再需要时释放。
- `TransferRepository`（可选）：管理任务状态，避免网络和界面代码耦合。

实现注意事项：

- 所有网络和大文件读写必须在后台线程执行；可用 Kotlin 协程配合 `Dispatchers.IO`。
- 使用文件选择器返回的 `content://` URI，通过 `ContentResolver.openInputStream()` 读取待发送文件。
- 使用 `ContentResolver` 和用户选择的目录 URI 写入接收文件，或使用应用专属目录作为首版默认位置。
- 在网络读写中检查协程取消状态，并关闭 socket/stream。
- 前台服务由用户明确启动并显示常驻通知；应用切到后台或锁屏时继续监听。服务停止、应用被强行停止/系统终止或设备重启后，不承诺自动恢复。
- 服务需能把待确认文件通知送达界面；若应用在后台，应提供通知入口让用户返回应用确认，不得因为界面不可见而自动接受文件。
- 在界面展示手机 Wi-Fi IPv4 地址；若未连接 Wi-Fi，提示用户先连接同一网络。

Android 查看本机 IPv4 可通过网络接口枚举获取并过滤回环地址。首版接收文件保存到应用专属 Downloads 目录；卸载应用会移除该目录文件。实际接口和网络权限行为应在目标 Android 版本的真机上验证。

### 7.1 iOS Swift 端实现拆分

建议目录：

```text
ios/
  LanFileTransfer.xcodeproj/
  LanFileTransfer/
    App/
      LanFileTransferApp.swift
    Models/
      PeerDevice.swift (also contains protocol and local-address helpers)
    Views/
      ContentView.swift
    Networking/
      TransferManager.swift (discovery, TCP listener, sender and receiver)
    Info.plist
```

- `ContentView`：已发现设备、手动 IP、选择文件、进度、错误状态和接收确认。
- `TransferManager`：实现 UDP 8887 公告收发、设备 ID 去重和 12 秒过期；以 TCP 8889 监听接收，以 TCP 8888 发送。
- `PeerDevice.swift`：包含设备模型、UTF-8 JSON 行协议、文件名校验、2 GiB 限额和本机 Wi-Fi IPv4 获取。
- 收到 offer 后等待用户确认，最多等待 120 秒；接受后使用临时文件流式写入并完成后移动为正式文件。
- 网络和大文件操作放入并发队列/Swift concurrency；向 SwiftUI 发布状态时切回主线程。取消、超时、断线时关闭连接并清理临时文件。
- 保存到 App Documents 或由用户通过文档选择器指定的位置；成功后再将临时文件移动/改名为最终文件，冲突时让用户选择。

## 8. 联调步骤

1. 手机和电脑连接同一个 Wi-Fi。确认该网络没有启用客户端隔离（AP/client isolation），且允许 UDP 广播。
2. 启动各端程序，确认电脑监听 TCP 8888、手机接收端监听 TCP 8889，设备列表能发现在线设备。
3. 从 Windows 设备列表选择手机，发送一个小文本文件并在手机上确认接收。
4. 从 Android 设备列表选择电脑，发送一个小文本文件并在电脑上确认接收。
5. 验证目标文件内容、文件名、大小和传输后可打开性。
6. Android 启动接收服务后，将应用切到后台并锁屏，确认仍能发现/接收传输请求，且用户仍需确认。
7. 再测试大文件、同名文件、用户拒收、发送中断、取消和目标磁盘空间不足。
8. 如果无法发现或连接，检查双方是否在同一网段、路由器是否允许 UDP 广播/设备互访、Windows 防火墙规则及 TCP 端口监听状态。
9. 用 iPhone 与 Windows/Android 真机测试 UDP 发现、手动 IPv4 连接、前台双向收发和用户确认；另外验证 iOS 切到后台后接收按设计暂停/不保证。

## 9. 测试清单

- [ ] 各端之间支持的方向均能发送并收到文件。
- [ ] 空文件、小文件和较大文件均正确；接收后大小与原文件一致。
- [ ] 文件名含空格、中文和常见扩展名时正常。
- [ ] 拒绝、取消、网络断开不会留下伪装成完整文件的残留文件。
- [ ] 非法 JSON、错误消息类型、负数大小、超限大小和恶意路径名会被拒绝。
- [ ] 同名文件不被静默覆盖。
- [ ] 传输期间界面仍可操作，进度更新正常。
- [ ] 两端能发现设备；设备离线后会从列表过期移除，网络切换后能重新发现。
- [ ] Android 接收服务运行时切到后台或锁屏，仍可接收请求；后台请求仍须用户确认。
- [ ] iOS App 前台能与 Windows/Android 双向传输；切到后台时 UI 明确显示接收监听不可保证。
- [ ] 停止应用后监听端口关闭，重启后可重新监听。
- [ ] 真实 Windows、Android 和 iPhone 设备之间完成端到端测试。

## 10. 分阶段开发计划

### 阶段一：最小可用版本

1. 先完成 UDP 设备发现，并在两端界面显示可用设备。
2. 实现 Android 前台接收服务、文件确认和 Windows `QTcpServer` 接收，验证手机到电脑的传输。
3. 按同一协议补齐 Android 发送端和 Windows 发送端。
4. 加入选择文件、保存目录、进度、取消和错误提示。
5. 在真实设备上验证后台/锁屏接收，并完成双向联调。

### 阶段二：体验改进

- 用户配对和设备身份验证，降低局域网内设备冒充风险。
- 最近设备和传输历史。
- 多文件传输（可逐文件复用单文件协议）。
- TLS、配对码或短期认证，以减少不可信局域网中的冒充和窃听风险。

不要在最小可用版本同时引入账号系统、云服务、复杂传输队列或自动运行接收文件等功能。

### iOS 端开发阶段

1. 在 Mac/Xcode 创建 iOS 项目并完成签名；配置本地网络用途说明。
2. 先实现手动 IP 的 TCP 8888 发送和 TCP 8889 前台接收，复用现有 JSON 行协议。
3. 实现文件选择、接收确认、流式存储、进度、取消和文件冲突处理。
4. 在真实 iPhone 上验证 UDP 8887 发现；如 Apple 本地网络权限/广播能力使实现受限，先保持手动 IP 可用，再决定是否升级为 Bonjour 并同步改造其他端。
5. 完成 iPhone 与 Windows、Android 的双向真机联调，确认 App 进入后台时的接收限制在 UI 中表达清楚。

## 11. 首版验收标准

- 不依赖互联网或第三方服务器。
- Windows Qt、Android 和 iOS 程序在同一 Wi-Fi 下可按各自平台限制双向互传文件。
- 用户能看到本机地址、传输进度、接收确认和明确的失败原因。
- 文件通过临时文件写入，成功后再完成落盘；失败不会被当作完整文件展示。
- 在用户提供的 Qt Creator 和 Android Studio 环境中可构建 Windows/Android 端；iOS 端需在 macOS/Xcode 环境构建、签名和部署。
