# 天创 710N1 采集适配

本版基于 [Veyra 2.2.5](https://github.com/Likely7/Veyra-NRVideo/releases/tag/v2.2.5) 和 [LocalizationPlus 2.2.5.2](https://github.com/liusihang/Veyra-LocalizationPlus/releases/tag/v2.2.5.2) 的 bb6348c 标签快照。天创适配从 2.2.4 分支移植。许可证和上游声明见 LICENSE、NOTICE.md 与 THIRD_PARTY_NOTICES.md。

## 使用

在采集设置中选择 710N1，启用 QCAP 原生采集，再选择 AMESDK 直通。使用自动格式时，游戏主菜单和对局切换 60 / 120 Hz 会重新协商。AMESDK 视频回调只保留一个待取帧，在 60→30 模式下可保住尚未消费的新画面。补帧策略按有效内容帧率判断是否生成中间帧。上游 2.2.5 提供固定刷新送显、DirectML VFG 和 GameSub 电台字幕（Shift+F7）。

## 构建和验证

在 VS 2022 x64 Native Tools 开发环境按上游说明配置 Qt 6.8.3、FFmpeg 和 NVIDIA 依赖。用 CMake 配置 Ninja Release 时设置 VEYRA_BUILD_QML_UI=ON、VEYRA_ENABLE_EXPERIMENTAL_DLSSNR=ON、VEYRA_DISPLAY_VERSION=2.2.5.2-QCAP-AME-Localization。性能优化 VFG 还需要 VEYRA_ORT_DML_ROOT 指向含 ort/build/native/include 和 dml/include 的目录。本版本使用 ONNX Runtime DirectML 1.24.4 与 DirectML 1.15.4。

构建 veyra_qml_ui、veyra_qcap_tests、veyra_live_timing_tests 和 veyra_gamesub_host_tests。在 LocalizationPlus 2.2.5.2 NVIDIA 包的 app 目录使用新播放器、同次构建的 shaders 和 qml/Veyra/CaptureSourceDialog.qml，厂商 x64 运行库及依赖放入播放器旁的 runtime/qcap。驱动和专有运行组件由使用者另行安装。

QCAP 测试目标生成模拟 QCAP DLL。在 x64 开发环境中，从 tests/fixtures/amesdk 运行下列命令构建模拟 AMESDK，再把输出 DLL 放入测试程序旁的 runtime/qcap，确保测试程序可加载匹配的 FFmpeg DLL。模拟 DLL 只用于独立测试目录。

    cl /nologo /DNOMINMAX /LD /EHsc /MD /std:c++20 fake.cpp /link /def:fake.def /out:AMESDK.X64.DLL

AMESDK 界面单测可用 Qt 的 qmltestrunner -import qml -input tests/qml/quick/tst_capture_ame.qml 运行。
## 采集优化和验证

- AMESDK 在比较画面时检查尚未读取的首帧。确认画面相同且时间戳连续时，保留首帧并省去重复上传。读取线程在比较期间取走首帧时，回调会补齐像素再提交。日志 ame-cadence 的 skippedUploadCopies 表示省下的拷贝次数。
- 请求关闭采集时可唤醒正在等待的信号监测线程，正常监测仍每 150 毫秒检查一次，连续两次变化才重连。
- 2026-12-13 本地通过 99 项模拟采集检查、17 项 Qt 采集界面检查、实时调度测试和 487 项字幕测试。模拟 59.94 Hz 输入时，NVIDIA VFG 识别约 29.97 fps 内容并按 2 倍提交。30 秒虚拟 60 Hz 网格测试通过。实际 HDMI 到显示器的延迟、游戏中的信号切换与字幕命中率需要另行实测。

## GTA VI 电台口播与歌词

使用对应发行版的两个 Full-Subtitles 分卷，按发行说明合并解压，将 GameSub 放在便携版根目录。直接运行平铺的 veyra_qml_ui.exe 时，把 app 内文件与 GameSub 放在同一目录。请保留 .distribution，首次启动会展开数据库。启用游戏音频后在「设置 → 游戏字幕增强」选择通道，Shift+F7 切换总开关。车内电台过滤为实验功能，漏字时可以关闭。

仓库仅提供源码和测试。字幕数据库、专有 SDK、模型、个人配置和运行库另行准备。
