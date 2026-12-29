# 强制门户中的默认浏览器交接

## 结论

目前没有一个网页 API 能从 Android、iOS、Windows、macOS 和 Linux 的系统登录小窗中强制打开系统默认浏览器。HTML 链接上的 `target="_blank"` 只请求新的浏览上下文，实际是否启动独立浏览器由操作系统或登录小窗决定。

IETF 的门户标准负责传递门户 API 地址和会话状态。RFC 8910 明确把用户如何完成门户交互留在标准范围之外。RFC 8910 定义 DHCP 和 IPv6 RA 如何传递 API URI。RFC 8908 定义 API，并要求 API 使用 HTTPS，`user-portal-url` 也必须通过 TLS 访问。

标准构建仍通过 DHCP Option 114 发布本地 HTTP API 地址。Apple 场所信息测试构建另使用 portal.test、本地测试根证书和 HTTPS API。这个证书只适合已安装测试信任根的设备，不能用于正式部署。RFC 8908 要求 API 和用户门户使用客户端可验证的 TLS 证书，严格实现可能忽略不符合要求的地址。

## 各平台的公开机制

### Android

Android 的公开机制是 `Intent`。Google Chrome 文档支持用户点击后通过 `intent:` URI 请求启动 Android 应用。没有指定包名时，`ACTION_VIEW` 交给系统解析可处理的应用，通常会使用用户设定的默认浏览器。Chrome 要求这类启动由明确的用户点击触发，并允许配置浏览器回退链接。

Android 在普通门户首页上使用 `intent:`。用户点击后，页面通过 `/arm/<编号>` 记录服务，再请求系统打开 `/handoff/<编号>`。ESP32 核对授权后用 HTTP 302 跳转至后台配置的 HTTPS 地址。系统可能要求确认或限制跳转。`/arm/` 和 `/handoff/` 都会尝试保存有效期为 120 秒的票据，同一 IP 已有有效票据时不会覆盖。后续到达通用 GET 处理逻辑的首个已授权请求会消费票据，状态轮询也可能先取走它。测试构建的 `/venue` 页面在所有平台上都使用普通 HTTPS 链接。

### iOS 和 iPadOS

Apple 提供系统 captive Wi-Fi 欢迎页，并提供应用级的 `UIApplication.open` API 让原生应用请求系统打开 URL。普通网页无法调用该 UIKit API，也没有跨应用的网页命令可指定 Safari 或用户选择的默认浏览器。

在 `portal.test` 测试构建中，兑换成功后页面通过 `location.replace` 在当前窗口进入 `/venue`。在一次 iPhone 实测中，用户点击该页的普通 HTTPS 服务链接后看到了 Safari 提示。这个结果没有验证系统是否读取了 `venue-info-url`，也不能保证其他设备会弹出提示。固件已移除 `x-safari-https`。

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
- Android 普通门户首页保留后台配置的服务名称，点击时尝试调用系统浏览器，并使用对应的 HTTPS 地址作为回退。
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
