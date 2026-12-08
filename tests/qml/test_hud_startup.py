#!/usr/bin/env python3
"""Exercise the production preview HUD binding from first caption through source close."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_video_overlay import Bridge, QGuiApplication, QQmlApplicationEngine, QQuickWindow, QUrl, ROOT, wait


app = QGuiApplication([])
engine = QQmlApplicationEngine()
bridge = Bridge()
bridge.caption = {}
engine.rootContext().setContextProperty('veyra', bridge)
warnings = []
engine.warnings.connect(lambda rows: warnings.extend(str(row) for row in rows))
source = (ROOT / 'qml/Veyra/Main.qml').read_text()
start = source.index('    readonly property var gameSubHudState:')
end = source.index('    // Where the picture sits', start)
harness = '''import QtQuick
Window {
    id:root; width:960; height:640; visible:true
    property string page:"min"
    property string shownPage:"min"
    property bool onboardingActive:false
    QtObject { id:toast; function show(message, persistent) {} }
    Item { id:videoHost; width:root.width-40; height:540 }
''' + source[start:end] + '\n}'
engine.loadData(harness.encode(), QUrl.fromLocalFile(str(ROOT / 'qml/Veyra/StartupTest.qml')))
assert engine.rootObjects(), warnings
owner = engine.rootObjects()[0]
wait(100)
assert not owner.findChildren(QQuickWindow), 'The preview HUD must not create a second window'
assert bridge.preview_states[-1]['active'] and not bridge.preview_states[-1]['caption']
assert bridge.preview_states[-1]['layout']['videoRect'].width() == 920
bridge.caption = dict(visible=True, source='radio', original='First startup caption', translation='首次启动字幕')
bridge.captionChanged.emit()
wait()
assert bridge.preview_states[-1]['caption'] == bridge.caption
assert bridge.preview_states[-1]['pixelRatio'] == owner.devicePixelRatio()
bridge.gameSubEnabled = False
wait()
assert bridge.preview_states[-1] == {'active':False}
bridge.gameSubEnabled = True
wait()
assert bridge.preview_states[-1]['caption'] == bridge.caption
bridge.caption = {}
bridge.captionChanged.emit()
wait()
assert not bridge.preview_states[-1]['caption']
owner.setWidth(1280)
wait()
assert bridge.preview_states[-1]['layout']['videoRect'].width() == 1240
bridge.caption = dict(visible=True, source='radio', original='Next caption', translation='下一条字幕')
bridge.captionChanged.emit()
wait()
assert bridge.preview_states[-1]['caption'] == bridge.caption
bridge.source_present = False
bridge.snapshotChanged.emit()
wait()
assert bridge.preview_states[-1] == {'active':False}
assert not bridge.recorded_states and not warnings, warnings
engine.deleteLater()
wait()
print('PRODUCTION_INLINE_HUD_STARTUP_AND_VIEWPORT_PASS')
