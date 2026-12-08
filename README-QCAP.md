# 天创 710N1 采集适配

本仓库基于 Likely7/Veyra-NRVideo 正式发布的 Veyra-2.2.4-source.zip。Git 标签 upstream-source-2.2.4 对应原始源码快照。用 git diff upstream-source-2.2.4..main 查看本地适配。许可证见 LICENSE 和 THIRD_PARTY_NOTICES.md。

## 使用

在采集设置中选择 710N1，启用 QCAP 原生采集，再选择 AMESDK 直通。使用自动格式时，游戏主菜单和对局切换 60 / 120 Hz 会重新协商。AMESDK 视频回调只保留一个待取帧，在 60→30 模式下可保住尚未消费的新画面。补帧策略按有效内容帧率判断是否生成中间帧。上游 2.2.4 提供固定刷新送显、DirectML VFG 和 GameSub 电台字幕（Shift+F7）。

## 构建和验证

在 VS 2022 x64 Native Tools 开发环境按上游说明配置 Qt 6.8.3、FFmpeg 和 NVIDIA 依赖。用 CMake 配置 Ninja Release 时设置 VEYRA_BUILD_QML_UI=ON、VEYRA_ENABLE_EXPERIMENTAL_DLSSNR=ON、VEYRA_DISPLAY_VERSION=2.2.4-QCAP-AME。性能优化 VFG 还需要 VEYRA_ORT_DML_ROOT 指向含 ort/build/native/include 和 dml/include 的目录。本版本使用 ONNX Runtime DirectML 1.24.4 与 DirectML 1.15.4。

构建 veyra_qml_ui、veyra_qcap_tests、veyra_live_timing_tests 和 veyra_gamesub_host_tests。在配套的 2.2.4 NVIDIA 运行目录使用新播放器和 qml/Veyra/CaptureSourceDialog.qml，厂商 x64 运行库及依赖放入播放器旁的 runtime/qcap。驱动和专有运行组件由使用者另行安装。

QCAP 测试目标生成模拟 QCAP DLL。在 x64 开发环境中，从 tests/fixtures/amesdk 运行下列命令构建模拟 AMESDK，再把输出 DLL 放入测试程序旁的 runtime/qcap，确保测试程序可加载匹配的 FFmpeg DLL。模拟 DLL 只用于独立测试目录。

    cl /nologo /DNOMINMAX /LD /EHsc /MD /std:c++20 fake.cpp /link /def:fake.def /out:AMESDK.X64.DLL

AMESDK 界面单测可用 Qt 的 qmltestrunner -import qml -input tests/qml/quick/tst_capture_ame.qml 运行。2026-12-07 本地构建通过 99 项采集检查、9 项界面检查和 GameSub 合成音频识别测试。模拟 59.94 Hz 输入时 RTX 4070 SUPER 运行了 FGX_Medium，识别出 29.97 fps 内容。60 Hz 送显验证使用虚拟刷新时钟。PS5 和 710N1 的物理端到端延迟未测。

## GTA VI 电台口播与歌词

本适配集成 [LocalizationPlus v2](https://github.com/liusihang/Veyra-LocalizationPlus/releases/tag/v2.2.x-LocalizationPlus-v2) 的播放器识别和 HUD。构建本仓库的播放器后，使用该版本 2.2.4 NVIDIA 包配套的 QML、着色器和 GameSub 运行组件，并用本仓库的 CaptureSourceDialog.qml 提供 710N1 设置。在平铺的运行目录中，GameSub、qml 与播放器同级。710N1 运行库仍放在 runtime/qcap。

[2026-12-07 字幕数据库与校验值](https://github.com/liusihang/Veyra-LocalizationPlus/releases/tag/localizationplus-db-2026.12.7) 单独提供。按发行说明在退出播放器后备份旧资源和 resources.json，将四个数据包解压到同一目录，保留 .distribution 和 prepare-needed.txt，用 GameSub 自带的 Python 执行 `-m gamesub.prepare_resources <GameSub目录>` 完成校验和还原。播放器需能收到游戏音频。进入「设置 → 游戏字幕增强」，启用总开关、电台播客和音乐歌词。按 Shift+F7 可切换总开关。
