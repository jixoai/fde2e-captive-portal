# 强制门户中的默认浏览器交接

## 结论

目前没有一个网页 API 能从 Android、iOS、Windows、macOS 和 Linux 的系统登录小窗中强制打开系统默认浏览器。HTML 链接上的 `target="_blank"` 只请求新的浏览上下文，实际是否启动独立浏览器由操作系统或登录小窗决定。

IETF 的门户标准负责传递门户 API 地址和会话状态。RFC 8910 明确把用户如何完成门户交互留在标准范围之外。RFC 8910 定义 DHCP 和 IPv6 RA 如何传递 API URI。RFC 8908 定义 API，并要求 API 使用 HTTPS，`user-portal-url` 也必须通过 TLS 访问。

本项目现在通过 DHCP Option 114 发布本地 HTTP API 地址。ESP32-S3 上的门户也使用 HTTP，没有可供客户端验证的受信任证书。因此这是兼容性提示，尚未实现 RFC 8908 要求的安全 API。严格实现可能忽略它。设备仍可能通过 HTTP 连通性探测发现门户，但一次手机测试不能证明所有平台都识别了该 DHCP 选项。

## 各平台的公开机制

### Android

Android 的公开机制是 `Intent`。Google Chrome 文档支持用户点击后通过 `intent:` URI 请求启动 Android 应用。没有指定包名时，`ACTION_VIEW` 交给系统解析可处理的应用，通常会使用用户设定的默认浏览器。Chrome 要求这类启动由明确的用户点击触发，并允许配置浏览器回退链接。

系统 captive portal 登录页可能使用受限的 WebView，厂商也可以定制处理方式。因此 Android `intent:` 是最佳努力路径，不能保证每台设备都会离开登录小窗。本项目每条服务只显示一个入口。用户点击时，门户先通过 `/arm/<编号>` 用 `sendBeacon` 记录目标服务，再尝试把系统浏览器交给 ESP32 的 `/handoff/<编号>`。ESP32 检查当前访客 IP 的授权状态后返回对应 HTTPS 地址的 HTTP 302。交接票据是一次性消费，同一 IP 已有未消费票据时不会续期或覆盖。Android 随后可能请求 `connectivitycheck` 等不同 Host 的连通性探测，ESP32 会在 120 秒内根据同一访客 IP 的交接票据对第一个匹配的已授权 GET 请求再次返回服务地址，随后立即清除票据，避免探测请求把浏览器重新带回门户首页。Android Intent 的回退地址是同一个服务地址。Android 仍可能显示安全确认，网页无法可靠取消或绕过。如果意图被系统小窗拦截，服务端仍可能通过后续门户请求使用交接票据跳到目标地址。如果系统完全没有请求 ESP32，网页无法观察到这次点击，用户仍需使用 Android 系统菜单里的“在浏览器中打开”。普通 HTTPS 服务链接继续使用同一交接票据机制。

### iOS 和 iPadOS

Apple 提供系统 captive Wi-Fi 欢迎页，并提供应用级的 `UIApplication.open` API 让原生应用请求系统打开 URL。普通网页无法调用该 UIKit API，也没有跨应用的网页命令可指定 Safari 或用户选择的默认浏览器。

当前测试固件额外尝试了 `com-apple-mobilesafari-tab:`，macOS Safari 尝试 `x-safari-https:`。这两个 scheme 没有 Apple 公开兼容性承诺，只用于现场实验。如果登录小窗仍显示门户，请使用系统提供的 Safari 或“在浏览器中打开”控制。网页仍不能保证调用系统默认浏览器。

### Windows

Microsoft 的 NCSI 会通过 HTTP 主动探测判断网络是否位于 captive portal 环境。它说明系统如何发现受限网络，没有定义网页启动系统默认浏览器的接口。门户窗口里的新标签行为由承载该窗口的系统组件决定。

给用户提供 HTTPS 地址和系统里的“在浏览器中打开”操作是通用做法。网页不能调用 Windows Shell 来启动默认浏览器。`microsoft-edge:` 会指定 Edge，不能代表系统默认浏览器。

### macOS

macOS 的系统网络登录界面与系统默认浏览器是两个不同的应用上下文。Apple 的 `NSWorkspace.open` 是 macOS 原生应用级 API。普通门户网页不能调用它来要求系统打开默认浏览器。

系统登录窗口允许外部浏览器操作时，引导用户使用该操作。否则让用户从系统菜单退出登录窗口，再在默认浏览器里打开门户给出的 HTTPS 地址。

### Linux

Linux 上的网络管理器、桌面环境和 captive portal 助手各自负责登录界面，行为随发行版和桌面环境变化。`xdg-open` 是本机进程调用的桌面命令，不是网页能执行的接口。

门户可以提供普通 HTTPS 链接，并说明如何在 GNOME、KDE 或其他桌面的登录窗口菜单中打开外部浏览器。不同桌面环境需要分别现场验证。

## 建议的产品行为

- 每个后台配置的服务只显示一个入口，入口文字直接使用后台保存的服务名称。
- Android 显示“在默认浏览器打开”，由用户直接点击触发 Android 意图，并将同一 HTTPS 服务地址作为回退。
- iOS、Windows、macOS 和 Linux 显示普通 HTTPS 链接，同时提示系统登录小窗可能要通过系统菜单退出。
- 不把 `target="_blank"` 文案描述成保证启动默认浏览器。
- 以后若要依赖 RFC 8908 的系统级门户发现，应为 API 和用户门户准备客户端可验证的 HTTPS 证书，并通过 DHCP 发布与证书主机名一致的 API 地址。

## 参考资料

- [RFC 8908，Captive Portal API](https://www.rfc-editor.org/rfc/rfc8908.html)
- [RFC 8910，Captive-Portal Identification in DHCP and Router Advertisements](https://www.rfc-editor.org/rfc/rfc8910.html)
- [RFC 8952，Captive Portal Architecture](https://www.rfc-editor.org/rfc/rfc8952.html)
- [Chrome，Android Intent URI](https://developer.chrome.com/docs/android/intents)
- [Android，Intent API](https://developer.android.com/reference/android/content/Intent)
- [Apple Support，Use captive Wi-Fi networks on iPhone or iPad](https://support.apple.com/en-us/102554)
- [Apple UIKit，UIApplication.open](https://developer.apple.com/documentation/uikit/uiapplication/open(_:options:completionhandler:))
- [Apple AppKit，NSWorkspace.open](https://developer.apple.com/documentation/appkit/nsworkspace/open(_:))
- [Microsoft，Network Connectivity Status Indicator](https://learn.microsoft.com/en-us/windows-server/networking/ncsi/ncsi-overview)
- [NetworkManager configuration reference](https://networkmanager.pages.freedesktop.org/NetworkManager/NetworkManager/NetworkManager.conf.html)
- [freedesktop.org，xdg-utils](https://www.freedesktop.org/wiki/Software/xdg-utils/)
