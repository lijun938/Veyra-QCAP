# Veyra-QCAP · 天创 710N1 采集卡适配版

用天创 710N1 把 PS5 Pro 的 HDMI 画面送入 Veyra，在 PC 上进行采集和补帧。本仓库基于 [Veyra 2.2.5](https://github.com/Likely7/Veyra-NRVideo)，由社区针对 710N1 的 QCAP 与 AMESDK 接口独立适配。

已集成 [LocalizationPlus 2.2.5.2](https://github.com/liusihang/Veyra-LocalizationPlus/releases/tag/v2.2.5.2)，支持电台、歌词、NPC 和警频。AMESDK 在保留未读首帧时跳过重复画面的上传拷贝。追求低延迟时可先关闭「补帧丝滑」。

## 开始使用

1. 在采集设置中选择天创 710N1，启用 **QCAP 原生采集**，再打开 **AMESDK 直通**。
2. 选择自动格式。主机从 60 Hz 菜单切入 120 Hz 对局或切回时，播放器会按新的 HDMI 信号重新协商。
3. 对于通过 60 Hz HDMI 输出的 30 帧游戏，可选 **60→30** 配合 VFG。AMESDK 会在重复画面到来时保留尚未取走的新画面。

本仓库提供适配源码和模拟设备测试。编译参数、厂商运行库放置位置和已验证的场景见[构建与验证说明](README-QCAP.md)。提交适配问题时，请附上采集卡型号、HDMI 输入格式和所选采集模式。[问题反馈](https://github.com/lijun938/Veyra-QCAP/issues)

[English](README_EN.md) · [原项目](https://github.com/Likely7/Veyra-NRVideo) · [许可证](LICENSE) · [第三方声明](THIRD_PARTY_NOTICES.md)
