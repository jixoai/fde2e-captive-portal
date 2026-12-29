# Apple 场所信息页测试

这个临时构建只用于自己的 ESP32-S3 和测试设备。标准构建不启用测试 HTTPS 服务。安装信任证书会改变设备的系统信任设置，测试结束后请移除。不要把测试证书分发给访客。

## 构建与证书

在已激活 ESP-IDF 5.5.2 的 PowerShell 中，先准备好本机 sdkconfig，再在仓库根目录执行下面的命令。脚本用 ESP-IDF Python 环境里的 cryptography 生成本地证书，已有证书会复用。

~~~powershell
python tools/portal_test_ca.py
if (-not (Test-Path -LiteralPath build/venue-test/sdkconfig)) {
    Copy-Item -LiteralPath sdkconfig -Destination build/venue-test/sdkconfig
}
$cfg = (Resolve-Path -LiteralPath build/venue-test/sdkconfig).Path
idf.py -B build/venue-test -DSHOP_CAPPORT_TEST=ON "-DSDKCONFIG=$cfg" build
~~~

测试构建在 build/venue-test 中。ESP-IDF 的 HTTPS 服务器组件需要启用。仅可将 Portal-Test-CA.cer 通过可信通道传给自己的设备。对照脚本输出核对 SHA-256 指纹。根签名密钥只在生成时存在，服务器私钥保存在 portal-test.h 及测试固件中。不要共享头文件、配置文件、固件和构建目录。服务端证书有效期为 30 天。换证前先移除旧的测试根证书，另存旧的测试目录，然后重新生成和构建。

## 设备准备

- 测试构建在路由器和访客两个接口提供同一份公开 DER 根证书。用 Safari 访问 http://192.168.50.1/Portal-Test-CA.cer 即可在访客网兑换前下载。若连接店内路由器，请用启动日志中 Management 地址的主机部分替换 192.168.50.1。请保留 http 和完整路径，勿加 /fde2e。此下载不需要电脑开启文件服务。
- HTTP 下载缺少来源认证。先在证书详细信息中比对 SHA-256 指纹与电脑上脚本输出，一致后再信任。如果设备无法查看指纹，请从电脑通过可信通道传输 .cer 文件。请勿根据网页上显示的指纹直接信任根证书。
- iPhone 或 iPad 打开收到的证书，在设置里的“已下载描述文件”或“通用 → VPN 与设备管理”中安装。然后在“通用 → 关于本机 → 证书信任设置”中，仅对刚刚核实的 ESP32 Portal Test CA 开启完全信任。
- Mac 用钥匙串访问导入测试根证书，检查指纹，在证书的信任设置里为安全套接字层设置始终信任。系统组件和用户钥匙串可能有不同信任范围。
- 测试后从 iPhone 和 iPad 移除这个描述文件，并在 Mac 上删除这张测试根证书。不要关闭系统的 HTTPS 验证。

## 连接后分开检查网络状态与系统入口

1. 让测试设备断开再连接访客 Wi-Fi，重新获取 DHCP Option 114。它指向 https://portal.test/api/captive-portal 。这个域名只在访客网 DNS 内指向 192.168.50.1。Android 也会收到同一 DHCP 选项，普通登录页上的 Android 点击逻辑仍沿用原来的方式。
2. 在可以保留网络连接的情况下，用 Safari 直接访问 https://portal.test/ ，应无证书警告。遇到警告时停止并核对证书、域名、设备时间和 DNS。私有根被浏览器信任不保证系统门户组件也接受。
3. 兑换前，接口应返回 `captive: true` 和 HTTPS 登录地址。兑换成功后，接口返回 `captive: false`、动态剩余秒数和 `venue-info-url`。登录页在当前窗口自动前往 `https://portal.test/venue`，标题变为“店内服务 · 场所信息”。在小窗内点击服务名称，分别记录是否出现打开浏览器的提示，以及确认后是否进入目标网页。
4. 单独检查系统是否在网络详情或通知中提供场所信息入口。串口中的 `CAPPORT GET` 只说明接口收到请求，手动访问也会产生同样的日志。`Venue page GET` 可能由兑换后的网页导航触发，不能单凭它判断系统是否使用了 `venue-info-url`。这个字段无法指定 Safari。
5. 如需退出试验，在确认串口与分区表匹配后使用普通构建重新写入应用。保留原始 NVS，不需要擦除整片闪存。重新连接网络使设备获得普通 DHCP 配置。

~~~powershell
idf.py -B build -DSHOP_CAPPORT_TEST=OFF build
idf.py -B build -p COM3 app-flash
~~~

参考 [RFC 8908](https://www.rfc-editor.org/rfc/rfc8908.html#section-5) 和 [Apple 关于手动安装证书的信任设置](https://support.apple.com/zh-cn/102390)。
