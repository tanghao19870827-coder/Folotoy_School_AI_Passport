# 随身校园工牌 v0.2.15 · Vibe 仪表盘

## 刷机和上手

1. 用 FoloToy 原厂桌面工具选择 `CityU-Macau-Passport-v0.2.15-vibe-full.bin`。这是从 `0x0` 写入的完整合并镜像。刷入后可能需要重新配网和配对，可先在原版本的网页里导出资料 JSON，并保留头像、校徽和名片的原图。
2. 首次开机按屏幕提示，用手机或电脑连接 `cityumacau_passport`（默认密码 `12345678`），在浏览器打开 `http://192.168.4.1`。扫描并选择可用的 2.4 GHz Wi‑Fi，填写密码、常驻地点与工牌资料后保存。设备联网并进入工牌主页即完成初始化。换网或重新进入配置页时，从应用菜单进入「设置 → 网络配置」。
3. 在主页长按下键打开应用菜单，长按上键显示整屏个人名片。应用菜单和设置用上下键选择，短按确认进入或修改，长按确认返回。名片页按确认返回主页。
4. 在配置网页的「个人名片」上传图片，裁剪后以 240 × 320 全屏展示。在「主页校徽」上传校徽（240 × 66）；在「资料与头像 → Key 钱包」填写 Base URL、API Key 和倍率。保存后已配对的电脑伴侣会自动读取配置，固件不会把 Key 显示在屏幕上。

## Token Dashboard 和电脑性能

在 Windows 打开 `电脑伴侣\启动电脑伴侣.cmd`。启动器优先使用包内离线依赖；若包内依赖不可用，才以 PyPI 为 fallback。保持伴侣窗口运行，进入工牌的 Vibe 仪表盘，电脑伴侣会自动搜索 `CampusBadge-xxxx` 并触发系统配对，在电脑系统弹窗输入工牌显示的六位码。Token、电脑性能和 Key 钱包共享同一次配对，状态栏出现蓝牙图标表示连接成功。在「设置」里可以关闭默认打开的蓝牙。

- **Token Dashboard** 设备页显示累计用量、单日峰值和近 7 天柱状图；网页版保留近 52 周热力图及来源筛选。上下键切换数据来源。使用量取自 Codex、Claude Code、Gemini CLI 和兼容版本 OpenCode 的本机日志，未读取到兼容数据的工具会显示状态。电脑端也可在浏览器打开 `http://127.0.0.1:8964` 看汇总。
- **电脑性能** 第一行显示 CPU/GPU 占用率，第二行显示内存/磁盘占用率和显存占用百分比；图表同时绘制 CPU、内存、GPU、显存最近 60 个采样。无法获取的指标显示 `--`。

## Key 钱包

Key 钱包完全由电脑伴侣处理。在 `http://192.168.4.1` 的「资料与头像 → Key 钱包」填写 Base URL、API Key 和倍率；电脑伴侣通过已认证 BLE 读取配置，使用标准 HTTP 客户端请求余额和模型列表，设备只接收固定长度 BLE 快照。API Key 不会显示在工牌屏幕、Token 快照或日志中。401/403 会显示为 Key 无效或无权限，其他错误会保留为可读的查询失败状态。

## 构建与校验

使用 ESP-IDF 5.5.3。在 `firmware` 下从 `sdkconfig.defaults` 创建独立构建配置并生成合并镜像。

```powershell
$env:SDKCONFIG_DEFAULTS = (Resolve-Path sdkconfig.defaults).Path
idf.py -B build_v0215_vibe -D 'SDKCONFIG=build_v0215_vibe/sdkconfig' build
idf.py -B build_v0215_vibe merge-bin -o FoloToy-AI-Passport-full.bin
python tools/verify_firmware.py build_v0215_vibe
python tools/archive_firmware.py create build_v0215_vibe --archive-root build/firmware
```

若屏幕未出现启动画面，将设备通过 USB 数据线连接电脑，在 ESP-IDF 终端执行 `idf.py -p COM端口号 monitor`。启动日志中的 `Boot checkpoint` 可确认程序是否完成屏幕首帧、网络与 BLE 初始化，以及首次页面绘制。

与交付镜像匹配的 ELF、MAP、分段镜像和校验清单在 `build/firmware/<完整镜像 SHA-256>/`。发布包中的 `SHA256SUMS.txt` 用于核对交付文件。

本版本将 Key 钱包的网络请求从 ESP32 移到电脑伴侣，设备端不执行 HTTPS 握手、证书校验或 JSON 解析，因此不会因 Key 钱包网络请求拖垮设备资源。

中文字库使用 SIL Open Font License 授权的思源黑体。Token Dashboard 复用的代码按 `LICENSE-Token-Dashboard` 所载 MIT 许可分发。
