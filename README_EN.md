# Veyra-QCAP for the Tianchuang 710N1

This community adaptation of [Veyra 2.2.5](https://github.com/Likely7/Veyra-NRVideo) connects a Tianchuang 710N1 HDMI capture card to Veyra through QCAP and AMESDK. It was developed for PS5 Pro capture and frame generation on a Windows PC.

Includes [LocalizationPlus 2.2.5.2](https://github.com/liusihang/Veyra-LocalizationPlus/releases/tag/v2.2.5.2). AMESDK avoids copying a repeat when the first copy is still unread. The optional FG Smooth mode trades some latency for steadier output.

Select the 710N1 in capture settings, enable native QCAP capture, and turn on AMESDK passthrough. Use the automatic format to follow the console when it switches between a 60 Hz menu and a 120 Hz game. For a 30 fps game carried over 60 Hz HDMI, the 60→30 mode can retain the first unread copy of a new frame for VFG.

[中文首页](README.md) · [Build and validation notes (Chinese)](README-QCAP.md) · [Report a capture issue](https://github.com/lijun938/Veyra-QCAP/issues) · [License](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)
