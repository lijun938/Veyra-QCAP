import QtQuick
import QtQuick.Controls
import QtTest
import Veyra

Item {
    id: fixture
    width: 1000; height: 900
    QtObject {
        id: backend
        property var preferences: ({qcapNativeCapture: false})
        property int preferenceWrites: 0
        function setPreference(key, value) {
            ++preferenceWrites
            const next = Object.assign({}, preferences)
            next[key] = value
            preferences = next
            return true
        }
        property bool captureQueryBusy: false
        property string liveOpeningText: ""
        property string captureSignalLevel: "idle"
        property string captureSignalText: "未连接"
        property string capturePreviewUrl: ""
        property string captureDeviceId: "dshow:test-card"
        property string captureDeviceLabel: "SC0710 PCI"
        property var captureDevices: []
        property bool captureBlackmagicDevice: false
        property bool captureMagewellDevice: false
        property string captureMagewellStatus: ""
        property bool captureQcapDevice: false
        property string captureQcapStatus: "710N1 · 当前支持 SDR YUY2；请关闭 PS5 HDR 后测试。"
        property var captureFormats: [{id:"qcap:auto"},{id:"ame:auto"}]
        property string captureFormatKey:"qcap:auto"
        property string captureFormatLabel: ""
        property var captureResolutionOptions: []
        property string captureResolutionId: ""
        property var captureFrameRateOptions: []
        property string captureFrameRateId: ""
        property var capturePixelOptions: []
        property string capturePixelId: ""
        property bool captureFormatCostHint: false
        property int captureHiddenFrameRates: 0
        property real captureRequestedFps: 0
        property var captureAudioInputs: []
        property int captureAudioChoice: -1
        property int captureAudioIngress: 0
        property bool captureVirtualAudioBusy: false
        property bool captureVirtualAudioInstalled: false
        property bool captureVirtualAudioRemovalBlocked: false
        property int captureColorSpace: 0
        property int captureColorRange: 0
        property int captureBufferMode: 0
        property bool captureForceSdr: false
        property bool captureFlipVertical: false
        property string captureStatus: ""
        property real captureFps: 120
        property string sourceSummary: "2560x1440"
        property string sourceFormatText: "YUY2"
        property var ps5Control: ({available: false, enabled: false, state: "off"})
        property var ps5Profiles: []
        property var ps5: ({profile: ""})
        function refreshCaptureDevices() {}
        function ps5Load() {}
        function ps5ControlSet(key, value) {}
        function ps5ControlRestart() {}
        function ps5SelectProfile(id) {}
        function ps5SendLoginPin(pin) {}
        function openCaptureDriverSettings(input) {}
        function openCaptureVirtualAudioVendor() {}
        function openCaptureWindowsListen() {}
        function setupCaptureVirtualAudio(remove) {}
        function stopPlayback() {}
        function startCaptureSession() { return false }
    }
    QtObject { id: legacy; function open() {} }
    Item {
        id: host
        anchors.fill: parent
        property string dialog: "capture"
        property real motionScale: 1
        function close() { dialog = "" }
        function startCapture() {}
    }
    CaptureSourceDialog {
        id: page
        property var veyra: backend
        dialogHost: host
        legacyPicker: legacy
    }
    TestCase {
        name: "CaptureQcapSwitch"
        when: windowShown
        function control() { return findChild(page, "capture-qcap") }
        function scrollTo(item) {
            let scroll = item.parent
            while (scroll && scroll.contentY === undefined) scroll = scroll.parent
            verify(scroll !== null, "capture dialog has a scrollable body")
            const y = item.mapToItem(scroll.contentItem, 0, 0).y
            scroll.contentY = Math.max(0, Math.min(y - 30, scroll.contentHeight - scroll.height))
            waitForPolish(fixture.Window.window)
        }
        function init() {
            backend.preferences = {qcapNativeCapture: false}
            backend.preferenceWrites = 0
            backend.captureQcapDevice = false
            backend.captureQueryBusy = false
            backend.liveOpeningText = ""
            backend.captureSignalLevel = "idle"
            backend.captureQcapStatus = "710N1 · 当前支持 SDR YUY2；请关闭 PS5 HDR 后测试。"
            host.dialog = "capture"
            tryCompare(page, "motionS", 1)
            waitForPolish(fixture.Window.window)
            scrollTo(control())
        }
        function test_default_off_is_available_before_native_selection() {
            const sw = control()
            verify(sw !== null)
            compare(sw.checked, false)
            compare(sw.enabled, true)
            const row = findChild(page, "capture-qcap-row")
            compare(row.label, "天创低延迟模式")
            compare(row.hint, backend.captureQcapStatus)
            const magewell = findChild(page, "capture-magewell-row")
            verify(row.mapToItem(page, 0, 0).y > magewell.mapToItem(page, 0, 0).y)
        }
        function test_ame_route_switch() {
            backend.captureQcapDevice=true
            const sw=findChild(page,"capture-amesdk")
            verify(sw!==null,"AMESDK control exists")
            scrollTo(sw);verify(sw.enabled)
            mouseClick(sw);compare(backend.captureFormatKey,"ame:auto")
            mouseClick(sw);compare(backend.captureFormatKey,"qcap:auto")
        }
        function test_click_writes_preference_and_keeps_binding() {
            const sw = control()
            mouseClick(sw)
            compare(backend.preferenceWrites, 1)
            compare(backend.preferences.qcapNativeCapture, true)
            compare(sw.checked, true)
            backend.setPreference("qcapNativeCapture", false)
            compare(sw.checked, false)
            backend.setPreference("qcapNativeCapture", true)
            compare(sw.checked, true)
        }
        function test_busy_opening_and_live_disable_data() {
            return [{tag: "query", field: "captureQueryBusy", value: true},
                    {tag: "opening", field: "liveOpeningText", value: "正在连接"},
                    {tag: "live", field: "captureSignalLevel", value: "ok"}]
        }
        function test_busy_opening_and_live_disable(data) {
            const sw = control()
            backend[data.field] = data.value
            compare(sw.enabled, false)
            mouseClick(sw)
            compare(backend.preferenceWrites, 0)
            compare(backend.preferences.qcapNativeCapture, false)
        }
        function test_qcap_driver_properties_and_runtime_hint() {
            const properties = findChild(page, "capture-driver-properties")
            compare(properties.enabled, true)
            backend.captureQcapDevice = true
            compare(properties.enabled, false)
            backend.captureQcapStatus = "找不到 64 位 QCAP 运行库"
            compare(findChild(page, "capture-qcap-row").hint, backend.captureQcapStatus)
            let colorRow = findChild(page, "capture-color-space").parent
            while (colorRow && colorRow.hint === undefined) colorRow = colorRow.parent
            verify(colorRow !== null)
            verify(colorRow.hint.indexOf("SDR YUY2") >= 0)
            verify(colorRow.hint.indexOf("关闭 PS5") >= 0)
        }
    }
}
