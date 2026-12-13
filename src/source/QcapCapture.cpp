#include "veyra/source/QcapCapture.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "veyra/Log.h"

namespace veyra::source::qcap {

namespace {

// QCAP's own ABI, declared here rather than including the 320 KB vendor header:
// the runtime is loaded on demand and a machine without it keeps working through
// DirectShow. Signatures are copied from QCAP.H 1.1.0.202.0.
using PfVideoPreview = ULONG(__cdecl*)(void*, double, BYTE*, ULONG, void*);
using PfAudioPreview = ULONG(__cdecl*)(void*, double, BYTE*, ULONG, void*);
using PfFormatChanged = ULONG(__cdecl*)(void*, ULONG, ULONG, ULONG, ULONG, BOOL, double, double, ULONG, ULONG, ULONG, void*);

constexpr ULONG kEnumByDeviceName = 0;      // QCAP_ENUM_TYPE_DEVICE_NAME
constexpr ULONG kFourccYuy2 = 0x32595559;   // 'YUY2'

std::atomic<bool> g_preference{false};
std::atomic<bool> g_active{false};
std::atomic<uint64_t> g_frames{0};
std::atomic<double> g_intervalMs{0};        // callback cadence, smoothed
std::atomic<double> g_jitterMs{0};          // mean absolute arrival/PTS interval mismatch, not queue depth
std::atomic<double> g_callbackMs{0};        // work on the SDK callback thread, measured in one host clock
std::atomic<double> g_clockOffsetMs{0};     // raw host-minus-device elapsed time; includes clock-rate drift
std::atomic<double> g_relativeOffsetMs{0};  // raw offset above the epoch minimum; diagnostic only
std::atomic<uint64_t> g_clockBreaks{0};
std::atomic<uint64_t> g_loggedFrames{0};
std::mutex g_statusMutex;
std::wstring g_lastError;

void setLastError(std::wstring text) {
    std::lock_guard lock(g_statusMutex);
    g_lastError = std::move(text);
}

std::wstring lastError() {
    std::lock_guard lock(g_statusMutex);
    return g_lastError;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(std::max(size, 0)), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::string ansi(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_ACP, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(std::max(size, 0)), '\0');
    if (size > 0) WideCharToMultiByte(CP_ACP, 0, text.c_str(), int(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::filesystem::path programDirectory() {
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, DWORD(std::size(buffer)));
    return std::filesystem::path(std::wstring(buffer, length)).parent_path();
}

// QCAP loads several of its own modules by bare name at RUN time (codecs, NDI,
// SCF...). Those lookups use the process search path, not the directory the DLL
// was loaded from, so the vendor folder has to be registered as a user directory
// or the SDK cannot start from runtime\qcap. Registered once per process.
bool registerRuntimeDirectory(const std::filesystem::path& directory) {
    static std::mutex mutex;
    static std::wstring registered;
    std::lock_guard lock(mutex);
    if (registered == directory.wstring()) return true;
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS))
        return false;
    if (!AddDllDirectory(directory.c_str())) return false;
    registered = directory.wstring();
    return true;
}

struct Api {
    HMODULE module = nullptr;
    std::wstring where;
    bool ready = false;

    LONG(__cdecl* getVersion)(ULONG*, ULONG*) = nullptr;
    LONG(__cdecl* enumerate)(ULONGLONG**, ULONG*, ULONGLONG**, ULONG*, ULONGLONG**, ULONG*, ULONGLONG**, ULONG*, ULONG) = nullptr;
    LONG(__cdecl* itemInfo)(UINT, ULONGLONG*, ULONG*, ULONG*) = nullptr;
    LONG(__cdecl* create)(CHAR*, UINT, HWND, PVOID*, BOOL, BOOL) = nullptr;
    LONG(__cdecl* destroy)(PVOID) = nullptr;
    LONG(__cdecl* run)(PVOID) = nullptr;
    LONG(__cdecl* halt)(PVOID) = nullptr;
    LONG(__cdecl* formatCount)(PVOID, ULONG*) = nullptr;
    LONG(__cdecl* formatAt)(PVOID, UINT, ULONG*, ULONG*, ULONG*, BOOL*, double*) = nullptr;
    LONG(__cdecl* setDefaultFormat)(PVOID, ULONG, ULONG, ULONG, BOOL, double) = nullptr;
    LONG(__cdecl* getDefaultFormat)(PVOID, ULONG*, ULONG*, ULONG*, BOOL*, double*) = nullptr;
    LONG(__cdecl* getCurrentInput)(PVOID, ULONG*, ULONG*, ULONG*, BOOL*, double*, double*) = nullptr;
    LONG(__cdecl* getAudioFormat)(PVOID, ULONG*, ULONG*, ULONG*) = nullptr;
    LONG(__cdecl* getAudioInputFormat)(PVOID, ULONG*, ULONG*, ULONG*) = nullptr;
    LONG(__cdecl* registerVideo)(PVOID, PfVideoPreview, PVOID) = nullptr;
    LONG(__cdecl* registerAudio)(PVOID, PfAudioPreview, PVOID) = nullptr;
    LONG(__cdecl* registerFormat)(PVOID, PfFormatChanged, PVOID) = nullptr;
    LONG(__cdecl* setPreviewProperty)(PVOID, ULONG, ULONG, ULONG) = nullptr;
    LONG(__cdecl* setDeinterlace)(PVOID, BOOL) = nullptr;
    LONG(__cdecl* setSystemConfiguration)(BOOL, BOOL, BOOL, BOOL, BOOL, ULONG, BOOL, CHAR*, BOOL, BOOL, BOOL, BOOL) = nullptr;
};

// Loaded once and kept for the life of the process: QCAP keeps global state and
// unloading it under a live graph is not a supported teardown.
Api& api() {
    static Api a = [] {
        Api x;
        const auto dir = programDirectory();
        const std::filesystem::path candidates[] = {
            dir / L"runtime" / L"qcap" / L"QCAP.X64.DLL",
            dir / L"QCAP.X64.DLL",
        };
        for (const auto& path : candidates) {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) continue;
            // The vendor folder must be on the process search path for the SDK's
            // own late LoadLibrary calls; LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR alone
            // only covers its static imports.
            if (!registerRuntimeDirectory(path.parent_path()))
                log::warn("qcap", std::format("AddDllDirectory {} failed error={}", narrow(path.parent_path().wstring()), uint32_t(GetLastError())));
            x.module = LoadLibraryExW(path.c_str(), nullptr,
                                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS);
            if (x.module) { x.where = path.wstring(); break; }
            log::error("qcap", std::format("LoadLibrary {} failed error={}", narrow(path.wstring()), uint32_t(GetLastError())));
        }
        if (!x.module) {
            x.module = LoadLibraryW(L"QCAP.X64.DLL");
            if (x.module) x.where = L"QCAP.X64.DLL (system)";
        }
        if (!x.module) { x.where = L"找不到 64 位 QCAP 运行库 QCAP.X64.DLL"; return x; }

        bool complete = true;
        const auto bind = [&](auto& slot, const char* name, bool required = true) {
            slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(x.module, name));
            if (!slot && required) { complete = false; log::error("qcap", std::format("missing export {}", name)); }
        };
        bind(x.getVersion, "QCAP_GET_VERSION", false);
        bind(x.enumerate, "QCAP_DEVICE_ENUMERATION");
        bind(x.itemInfo, "QCAP_GET_DEVICE_ENUMERATION_ITEM_INFO", false);
        bind(x.create, "QCAP_CREATE");
        bind(x.destroy, "QCAP_DESTROY");
        bind(x.run, "QCAP_RUN");
        bind(x.halt, "QCAP_STOP");
        bind(x.formatCount, "QCAP_GET_VIDEO_COUNT_OF_SUPPORT_OUTPUT_FORMATS");
        bind(x.formatAt, "QCAP_GET_VIDEO_SUPPORT_OUTPUT_FORMAT");
        bind(x.setDefaultFormat, "QCAP_SET_VIDEO_DEFAULT_OUTPUT_FORMAT");
        bind(x.getDefaultFormat, "QCAP_GET_VIDEO_DEFAULT_OUTPUT_FORMAT");
        bind(x.getCurrentInput, "QCAP_GET_VIDEO_CURRENT_INPUT_FORMAT_EX", false);
        bind(x.getAudioFormat, "QCAP_GET_AUDIO_DEFAULT_OUTPUT_FORMAT");
        bind(x.getAudioInputFormat, "QCAP_GET_AUDIO_CURRENT_INPUT_FORMAT", false);
        bind(x.registerVideo, "QCAP_REGISTER_VIDEO_PREVIEW_CALLBACK");
        bind(x.registerAudio, "QCAP_REGISTER_AUDIO_PREVIEW_CALLBACK");
        bind(x.registerFormat, "QCAP_REGISTER_FORMAT_CHANGED_CALLBACK_EX", false);
        bind(x.setPreviewProperty, "QCAP_SET_VIDEO_PREVIEW_PROPERTY_EX", false);
        bind(x.setDeinterlace, "QCAP_SET_VIDEO_DEINTERLACE", false);
        bind(x.setSystemConfiguration, "QCAP_SET_SYSTEM_CONFIGURATION", false);
        if (!complete) { x.where += L"（缺少必要的导出函数）"; return x; }
        if (x.getVersion) {
            ULONG major = 0, minor = 0;
            if (x.getVersion(&major, &minor) == 0)
                log::info("qcap", std::format("runtime {} version={}.{}", narrow(x.where), major, minor));
        } else {
            log::info("qcap", std::format("runtime {} ready", narrow(x.where)));
        }
        x.ready = true;
        return x;
    }();
    return a;
}

// A QCAP device entry packs a ten-character hardware name into eight bytes:
//   "SC0710 PCI" -> 'S','C',0x07,0x10,'\0','P','C','I'
// (two letters, four digits as two BCD bytes, one separator stored as NUL, three letters).
std::wstring decodeDeviceName(ULONGLONG id) {
    unsigned char b[8]{};
    for (int i = 0; i < 8; ++i) b[i] = static_cast<unsigned char>((id >> (56 - 8 * i)) & 0xFF);
    const auto digit = [](unsigned char nibble) -> wchar_t {
        return nibble <= 9 ? wchar_t(L'0' + nibble) : wchar_t(0xFFFD);
    };
    std::wstring name;
    name.reserve(10);
    name.push_back(wchar_t(b[0]));
    name.push_back(wchar_t(b[1]));
    name.push_back(digit(b[2] >> 4));
    name.push_back(digit(b[2] & 0x0F));
    name.push_back(digit(b[3] >> 4));
    name.push_back(digit(b[3] & 0x0F));
    name.push_back(b[4] == 0 ? L' ' : wchar_t(b[4]));
    name.push_back(wchar_t(b[5]));
    name.push_back(wchar_t(b[6]));
    name.push_back(wchar_t(b[7]));
    const auto printable = [](wchar_t c) { return c >= 0x20 && c < 0x7F; };
    if (!std::all_of(name.begin(), name.end(), printable)) return {};
    return name;
}

struct Target {
    std::wstring name;
    uint32_t index = 0;
};

bool parsePath(std::wstring_view path, Target& target) {
    if (!path.starts_with(L"qcap://")) return false;
    const auto rest = path.substr(7);
    const auto slash = rest.rfind(L'/');
    if (slash == std::wstring_view::npos || slash == 0 || slash + 1 >= rest.size()) return false;
    const auto name = rest.substr(0, slash);
    if (name.find(L'/') != std::wstring_view::npos) return false;
    const auto digits = rest.substr(slash + 1);
    if (digits.size() > 10) return false;
    uint64_t value = 0;
    for (const wchar_t c : digits) {
        if (c < L'0' || c > L'9') return false;
        value = value * 10 + uint64_t(c - L'0');
        if (value > 0xFFFFFFFFull) return false;
    }
    target.name.assign(name);
    target.index = uint32_t(value);
    return true;
}

std::wstring makePath(const std::wstring& name, uint32_t index) {
    return std::format(L"qcap://{}/{}", name, index);
}

struct FormatKey {
    uint32_t width = 0, height = 0;
    int64_t duration100ns = 0;
};

bool parseDigits(std::wstring_view token, uint64_t& value) {
    if (token.empty() || token.size() > 10) return false;
    value = 0;
    for (const wchar_t c : token) {
        if (c < L'0' || c > L'9') return false;
        value = value * 10 + uint64_t(c - L'0');
        if (value > 0xFFFFFFFFull) return false;
    }
    return true;
}

bool parseKey(std::wstring_view key, FormatKey& out) {
    // qcap:yuy2:<width>:<height>:<100ns frame duration>
    constexpr std::wstring_view prefix = L"qcap:yuy2:";
    if (!key.starts_with(prefix)) return false;
    auto rest = key.substr(prefix.size());
    uint64_t parts[3]{};
    for (int i = 0; i < 3; ++i) {
        const auto colon = rest.find(L':');
        const auto token = i == 2 ? rest : rest.substr(0, colon);
        if (i < 2 && colon == std::wstring_view::npos) return false;
        if (!parseDigits(token, parts[i])) return false;
        if (i < 2) rest = rest.substr(colon + 1);
    }
    if (!parts[0] || !parts[1] || !parts[2]) return false;
    out.width = uint32_t(parts[0]);
    out.height = uint32_t(parts[1]);
    out.duration100ns = int64_t(parts[2]);
    return true;
}

int64_t frameDuration(double fps) {
    return fps > 0 ? int64_t(std::llround(1e7 / fps)) : 0;
}

// SDK capability tables often use 60/120 while the live HDMI signal is
// 59.94/119.88. Compare rate families, never integer frame-duration equality.
bool sameRateFamily(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) && a > 0 && b > 0 &&
           std::abs(a - b) <= std::max(a, b) * 0.002;
}

std::wstring makeKey(uint32_t width, uint32_t height, double fps) {
    return std::format(L"qcap:yuy2:{}:{}:{}", width, height, frameDuration(fps));
}

std::vector<ULONGLONG> videoEntries(Api& a, std::wstring& why) {
    ULONGLONG* video = nullptr; ULONG videoCount = 0;
    ULONGLONG* encoder = nullptr; ULONG encoderCount = 0;
    ULONGLONG* audio = nullptr; ULONG audioCount = 0;
    ULONGLONG* audioEncoder = nullptr; ULONG audioEncoderCount = 0;
    const LONG rc = a.enumerate(&video, &videoCount, &encoder, &encoderCount, &audio, &audioCount, &audioEncoder, &audioEncoderCount, kEnumByDeviceName);
    if (rc != 0 || !video) { why = std::format(L"QCAP 设备枚举失败（代码 {}）", rc); return {}; }
    return std::vector<ULONGLONG>(video, video + videoCount);
}

struct DeviceState {
    void* handle = nullptr;
    std::wstring path, name;
};

void destroy(DeviceState& device) {
    if (!device.handle) return;
    api().destroy(device.handle);
    device.handle = nullptr;
}

// QCAP's process-global defaults are applied when the SDK first builds its graph.
// The vendor default keeps DirectShow's Enhanced Video Renderer enabled even for a
// callback-only consumer; that is one more stage that can hold a frame before the
// preview callback runs, so it is worth being able to turn it off and measure.
// VEYRA_QCAP_EVR=0 disables it; unset (or =1) keeps vendor behaviour exactly as
// before, so an existing install changes nothing until the environment says so.
void applySystemConfiguration() {
    static std::once_flag once;
    std::call_once(once, [] {
        // Default path leaves QCAP's process-global state completely untouched: the
        // export is only called when the environment explicitly asks for a value.
        char value[8]{};
        if (GetEnvironmentVariableA("VEYRA_QCAP_EVR", value, sizeof value) == 0) return;
        auto& a = api();
        if (!a.ready || !a.setSystemConfiguration) {
            log::info("qcap", "system configuration skipped (runtime unavailable or export missing); vendor defaults apply");
            return;
        }
        const BOOL evr = value[0] == '0' ? FALSE : TRUE;
        const LONG rc = a.setSystemConfiguration(TRUE, TRUE, TRUE, TRUE, TRUE, 3000, FALSE, nullptr, FALSE, evr, FALSE, TRUE);
        log::info("qcap", std::format("system configuration evr={} rc={} (only applied when VEYRA_QCAP_EVR is set)", evr ? 1 : 0, rc));
    });
}

bool create(const Target& target, DeviceState& device, std::wstring& why) {
    auto& a = api();
    if (!a.ready) { why = a.where; return false; }
    applySystemConfiguration();
    CHAR name[128]{};
    const auto text = ansi(target.name);
    if (text.empty() || text.size() >= std::size(name)) { why = L"QCAP 设备名称无效"; return false; }
    std::memcpy(name, text.data(), text.size());
    void* handle = nullptr;
    const LONG rc = a.create(name, target.index, nullptr, &handle, FALSE, FALSE);
    if (rc != 0 || !handle) {
        why = std::format(L"QCAP 无法打开设备 {} #{}（QCAP_CREATE 代码 {}）", target.name, target.index, rc);
        return false;
    }
    device.handle = handle;
    device.name = target.name;
    device.path = makePath(target.name, target.index);
    return true;
}

struct EnumeratedFormat {
    ULONG color = 0, width = 0, height = 0;
    BOOL interlaced = FALSE;
    double fps = 0;
};

std::vector<EnumeratedFormat> enumerateFormats(void* handle) {
    auto& a = api();
    std::vector<EnumeratedFormat> out;
    ULONG count = 0;
    if (a.formatCount(handle, &count) != 0 || !count || count > 4096) return out;
    out.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        EnumeratedFormat format;
        if (a.formatAt(handle, i, &format.color, &format.width, &format.height, &format.interlaced, &format.fps) != 0) continue;
        out.push_back(format);
    }
    return out;
}

std::wstring statusSnapshot() {
    if (g_active.load()) {
        const double interval = g_intervalMs.load();
        const auto frames = g_frames.load();
        auto logged = g_loggedFrames.load();
        // statusSnapshot runs on the UI thread, never block the SDK callback on logging.
        if (frames >= logged + 600 && g_loggedFrames.compare_exchange_strong(logged, frames))
            log::info("qcap-timing", std::format("frames={} callbackIntervalMs={:.3f} arrivalJitterMs={:.3f} callbackWorkMs={:.3f} rawClockOffsetMs={:.3f} relativeClockOffsetMs={:.3f} clockBreaks={} (raw offsets include device/host clock drift; neither offset nor jitter is queue depth or HDMI-to-display latency)",
                frames, interval, g_jitterMs.load(), g_callbackMs.load(), g_clockOffsetMs.load(), g_relativeOffsetMs.load(), g_clockBreaks.load()));
        if (interval > 0)
            return std::format(L"采集中 · 间隔 {:.2f} ms · 抖动 {:.2f} ms · 回调处理 {:.2f} ms · {} 帧（非总延迟）",
                               interval, g_jitterMs.load(), g_callbackMs.load(), frames);
        return L"天创低延迟采集中";
    }
    const auto error = lastError();
    return error.empty() ? std::wstring() : L"未启用：" + error;
}

} // namespace

bool isPath(std::wstring_view path) {
    Target target;
    return parsePath(path, target);
}

void setNativeCapturePreference(bool enabled) {
    if (g_preference.exchange(enabled) != enabled)
        log::info("qcap", std::format("native capture preference={} (takes effect on the next connect)", enabled));
}

bool nativeCapturePreference() { return g_preference.load(); }

bool runtimeAvailable(std::wstring* detail) {
    auto& a = api();
    if (detail) *detail = a.where;
    return a.ready;
}

std::wstring statusText() { return statusSnapshot(); }

std::vector<Device> devices() {
    auto& a = api();
    std::vector<Device> out;
    if (!a.ready) { setLastError(a.where); return out; }
    std::wstring why;
    const auto entries = videoEntries(a, why);
    for (size_t i = 0; i < entries.size(); ++i) {
        Device device;
        device.name = decodeDeviceName(entries[i]);
        if (device.name.empty()) device.name = std::format(L"QCAP 设备 {}", i);
        device.path = makePath(device.name, uint32_t(i));
        out.push_back(std::move(device));
    }
    if (out.empty() && !why.empty()) setLastError(std::move(why));
    return out;
}

std::vector<Mode> modes(std::wstring_view path) {
    auto& a = api();
    std::vector<Mode> out;
    Target target;
    if (!parsePath(path, target)) { setLastError(L"QCAP 设备路径无效"); return out; }
    if (!a.ready) { setLastError(a.where); return out; }
    DeviceState device;
    std::wstring why;
    if (!create(target, device, why)) { setLastError(why); return out; }
    for (const auto& format : enumerateFormats(device.handle)) {
        if (format.color != kFourccYuy2 || format.interlaced || format.width < 2 || !format.height || format.fps <= 0) continue;
        const auto key = makeKey(format.width, format.height, format.fps);
        // QCAP repeats the same format once per input port (and for some RGB
        // variants); the picker only wants one entry per real format.
        if (std::any_of(out.begin(), out.end(), [&](const Mode& mode) { return mode.key == key; })) continue;
        out.push_back({format.width, format.height, format.fps, key});
    }
    destroy(device);
    if (!out.empty()) setLastError(std::wstring());
    return out;
}

#include "ame-api.inc"

struct Capture::Impl {
#include "ame-session.inc"
    using VideoCallback = std::function<void(const Frame&)>;
    using AudioCallback = std::function<void(const void*, size_t, int64_t)>;

    DeviceState device;
    std::wstring key, error;
    uint32_t width = 0, height = 0, stride = 0;
    size_t bytes = 0;
    int64_t duration100ns = 0;
    AudioFormat audio;
    bool wantsAudio = false, configured = false, running = false, reopen = false;

    mutable std::mutex mutex;
    // start() publishes these before enabling delivery; stop() clears them only
    // after disabling delivery, unregistering callbacks and draining in-flight
    // calls. The SDK thread can therefore invoke them without a per-frame lock
    // or std::function copy.
    VideoCallback onVideo;
    AudioCallback onAudio;
    std::atomic<int> inFlight{0};
    std::atomic<bool> delivering{false};

    std::atomic<int64_t> firstSample100ns{0};
    std::atomic<int64_t> firstArrival100ns{0};
    std::atomic<bool> timelineInitialized{false};
    std::atomic<double> bestDelayMs{std::numeric_limits<double>::infinity()};
    std::atomic<int64_t> lastArrival100ns{0};
    std::atomic<int64_t> lastSample100ns{0};
    std::atomic<double> intervalAverageMs{0};

    static int64_t now100ns() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    }

    void resetTimeline() {
        firstSample100ns = 0;
        firstArrival100ns = 0;
        timelineInitialized = false;
        bestDelayMs = std::numeric_limits<double>::infinity();
        lastArrival100ns = 0;
        lastSample100ns = 0;
        intervalAverageMs = 0;
        g_frames = 0;
        g_intervalMs = 0;
        g_jitterMs = 0;
        g_callbackMs = 0;
        g_clockOffsetMs = 0;
        g_relativeOffsetMs = 0;
        g_clockBreaks = 0;
        g_loggedFrames = 0;
    }

    void deliverVideo(double sampleTime, const BYTE* data, ULONG length) {
        const int64_t arrival = now100ns();
        if (!delivering.load(std::memory_order_acquire)) return;
        // QCAP posts an empty callback at stream/format boundaries (and while
        // the input is still locking). It carries nothing to render, so it is
        // not a layout error: only a non-empty frame of the wrong size is.
        if (!data || !length) return;
        if (size_t(length) != bytes) {
            std::lock_guard lock(mutex);
            reopen = true;
            error = std::format(L"QCAP 送来的帧为 {} 字节，与协商的 {} 字节不一致；正在重新协商采集", length, bytes);
            return;
        }
        if (!onVideo) return;
        const int64_t pts = int64_t(std::llround(sampleTime * 1e7));
        if (pts < 0) return;
        Frame frame;
        frame.data = data;
        frame.bytes = length;
        frame.width = width;
        frame.height = height;
        frame.stride = stride;
        frame.pts100ns = pts;
        frame.duration100ns = duration100ns;
        frame.discontinuity = false;
        onVideo(frame);
        updateLatency(pts, arrival, now100ns());
    }

    void deliverAudio(double sampleTime, const BYTE* data, ULONG length) {
        if (!delivering.load(std::memory_order_acquire)) return;
        if (!data || !length || length % 4) return;
        if (!onAudio) return;
        const int64_t pts = int64_t(std::llround(sampleTime * 1e7));
        if (pts < 0) return;
        onAudio(data, size_t(length), pts);
    }

    // Device PTS and host time are distinct clocks. Their cumulative difference
    // is NOT a queue measurement. Show interval jitter and callback work instead;
    // retain the uncorrected offset for diagnosis so real stalls are not hidden.
    void updateLatency(int64_t sample100ns, int64_t arrival, int64_t completed) {
        const bool initialized = timelineInitialized.load(std::memory_order_relaxed);
        const int64_t previous = lastArrival100ns.load(std::memory_order_relaxed);
        const int64_t previousSample = lastSample100ns.load(std::memory_order_relaxed);
        const bool clockBreak = initialized && (sample100ns <= previousSample || arrival <= previous);
        const double workMs = std::max(0.0, double(completed - arrival) / 10000.0);
        if (!initialized || clockBreak) {
            if (clockBreak) ++g_clockBreaks;
            firstSample100ns.store(sample100ns, std::memory_order_relaxed);
            firstArrival100ns.store(arrival, std::memory_order_relaxed);
            bestDelayMs.store(0, std::memory_order_relaxed);
            intervalAverageMs = 0;
            g_intervalMs = 0;
            g_jitterMs = 0;
            g_callbackMs = workMs;
            g_clockOffsetMs = 0;
            g_relativeOffsetMs = 0;
            timelineInitialized.store(true, std::memory_order_relaxed);
        } else {
            const double interval = double(arrival - previous) / 10000.0;
            const double sampleInterval = double(sample100ns - previousSample) / 10000.0;
            const double oldAverage = intervalAverageMs.load(std::memory_order_relaxed);
            const double average = oldAverage > 0 ? oldAverage * 0.97 + interval * 0.03 : interval;
            intervalAverageMs.store(average, std::memory_order_relaxed);
            g_intervalMs = average;
            g_jitterMs = g_jitterMs.load(std::memory_order_relaxed) * 0.97 + std::abs(interval - sampleInterval) * 0.03;
            g_callbackMs = g_callbackMs.load(std::memory_order_relaxed) * 0.97 + workMs * 0.03;
            const double delayMs = (double(arrival - firstArrival100ns.load(std::memory_order_relaxed)) -
                                    double(sample100ns - firstSample100ns.load(std::memory_order_relaxed))) / 10000.0;
            const double best = std::min(bestDelayMs.load(std::memory_order_relaxed), delayMs);
            bestDelayMs.store(best, std::memory_order_relaxed);
            g_clockOffsetMs = delayMs;
            g_relativeOffsetMs = std::max(0.0, delayMs - best);
        }
        lastArrival100ns.store(arrival, std::memory_order_relaxed);
        lastSample100ns.store(sample100ns, std::memory_order_relaxed);
        ++g_frames;
    }

    static ULONG __cdecl videoThunk(void*, double sampleTime, BYTE* data, ULONG length, void* user) {
        auto* self = static_cast<Impl*>(user);
        self->inFlight.fetch_add(1, std::memory_order_acq_rel);
        self->deliverVideo(sampleTime, data, length);
        self->inFlight.fetch_sub(1, std::memory_order_acq_rel);
        return 0;
    }

    static ULONG __cdecl audioThunk(void*, double sampleTime, BYTE* data, ULONG length, void* user) {
        auto* self = static_cast<Impl*>(user);
        self->inFlight.fetch_add(1, std::memory_order_acq_rel);
        self->deliverAudio(sampleTime, data, length);
        self->inFlight.fetch_sub(1, std::memory_order_acq_rel);
        return 0;
    }

    static ULONG __cdecl formatThunk(void*, ULONG videoInput, ULONG audioInput, ULONG frameWidth, ULONG frameHeight, BOOL interlaced,
                                     double nativeFps, double grabFps, ULONG channels, ULONG bits, ULONG rate, void* user) {
        auto* self = static_cast<Impl*>(user);
        bool changed = false;
        {
            std::lock_guard lock(self->mutex);
            if (!self->running) return 0;
            const bool same = frameWidth == self->width && frameHeight == self->height && !interlaced &&
                              sameRateFamily(nativeFps, self->duration100ns > 0 ? 1e7 / self->duration100ns : 0);
            if (!same) {
                self->reopen = true;
                self->error = std::format(L"QCAP 输入制式已变为 {}x{}@{:.3f}（隔行={}），正在重新协商采集",
                                          frameWidth, frameHeight, nativeFps, interlaced ? 1 : 0);
                changed = true;
            }
        }
        // Logging outside the lock: this callback runs on the SDK's thread and the
        // log sink can block on disk.
        log::info("qcap", std::format("format-changed{} input={}/{} extent={}x{} interlaced={} nativeFps={:.3f} grabFps={:.3f} audio={}ch/{}bit/{}Hz",
                                      changed ? " (reopen requested)" : "", videoInput, audioInput, frameWidth, frameHeight,
                                      interlaced ? 1 : 0, nativeFps, grabFps, channels, bits, rate));
        return 0;
    }
};

Capture::Capture() : p_(std::make_unique<Impl>()) {}
Capture::~Capture() { stop(); }

bool Capture::configure(std::wstring_view path, std::wstring_view key, bool audio) {
    stop();
    auto& p = *p_;
    {
        std::lock_guard lock(p.mutex);
        p.error.clear();
        p.reopen = false;
        p.configured = false;
        p.wantsAudio = audio;
        p.audio = {};
    }
    auto& a = api();
    Target target;
    if (!parsePath(path, target)) { std::lock_guard lock(p.mutex); p.error = L"QCAP 设备路径无效"; setLastError(p.error); return false; }
    if (!a.ready) { std::lock_guard lock(p.mutex); p.error = a.where; setLastError(p.error); return false; }
    if (key == L"ame:auto") {
        // The engine owner thread initializes COM for native capture.
        return p.configureAme(target,audio);
    }
    FormatKey requested;
    const bool followInput = key == L"qcap:auto";
    if (!followInput && !parseKey(key, requested)) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 格式标识无效，请刷新格式列表后重新选择";
        setLastError(p.error);
        return false;
    }

    // QCAP builds its graph on the calling thread and needs COM initialized.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE)
        log::warn("qcap", std::format("CoInitializeEx failed hr=0x{:08X}", uint32_t(com)));

    std::wstring why;
    if (!create(target, p.device, why)) { std::lock_guard lock(p.mutex); p.error = why; setLastError(why); return false; }

    // Native is the HDMI rate; grab may still describe the previous output.
    double inputFps = 0;
    if (followInput) {
        ULONG inputColor = 0, inputWidth = 0, inputHeight = 0;
        BOOL inputInterlaced = FALSE;
        double grabFps = 0;
        const bool valid = a.getCurrentInput &&
            a.getCurrentInput(p.device.handle, &inputColor, &inputWidth, &inputHeight,
                              &inputInterlaced, &inputFps, &grabFps) == 0 &&
            inputWidth >= 2 && inputWidth <= 3840 && !(inputWidth % 2) &&
            inputHeight > 0 && inputHeight <= 2160 && !inputInterlaced &&
            std::isfinite(inputFps) && inputFps >= 1 && inputFps <= 240;
        if (!valid) {
            { std::lock_guard lock(p.mutex); p.error = L"QCAP 正在等待稳定的逐行输入信号"; setLastError(p.error); }
            destroy(p.device);
            return false;
        }
        requested.width = inputWidth;
        requested.height = inputHeight;
        requested.duration100ns = frameDuration(inputFps);
    }
    const auto formats = enumerateFormats(p.device.handle);
    const auto chosen = std::find_if(formats.begin(), formats.end(), [&](const EnumeratedFormat& f) {
        return f.color == kFourccYuy2 && !f.interlaced && f.width == requested.width && f.height == requested.height &&
               (followInput ? sameRateFamily(f.fps, inputFps) : frameDuration(f.fps) == requested.duration100ns);
    });
    if (chosen == formats.end()) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 格式已失效，请刷新后重新选择逐行 YUY2 格式";
        setLastError(p.error);
        destroy(p.device);
        return false;
    }
    // Use the SDK's own frame rate value: recomputing it from the rounded 100 ns
    // duration would ask for 120.00048 fps where the format list says 120.
    const double fps = chosen->fps;
    if (followInput) {
        requested.duration100ns = frameDuration(fps);
        log::info("qcap", std::format("auto input {}x{}@{:.3f} -> supported output {:.3f}",
                                      requested.width, requested.height, inputFps, fps));
    }
    if (a.setDefaultFormat(p.device.handle, kFourccYuy2, requested.width, requested.height, FALSE, fps) != 0) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 拒绝设置逐行 YUY2 输出格式";
        setLastError(p.error);
        destroy(p.device);
        return false;
    }
    // Read back what the SDK negotiated instead of trusting the request.
    ULONG color = 0, width = 0, height = 0;
    BOOL interlaced = FALSE;
    double negotiated = 0;
    if (a.getDefaultFormat(p.device.handle, &color, &width, &height, &interlaced, &negotiated) != 0) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 无法回读输出格式";
        setLastError(p.error);
        destroy(p.device);
        return false;
    }
    if (color != kFourccYuy2 || width != requested.width || height != requested.height || interlaced ||
        frameDuration(negotiated) != requested.duration100ns) {
        {
            std::lock_guard lock(p.mutex);
            p.error = std::format(L"QCAP 实际输出格式为 0x{:08X} {}x{}@{:.3f}（隔行={}），与所选逐行 YUY2 不一致",
                                  uint32_t(color), width, height, negotiated, interlaced ? 1 : 0);
            setLastError(p.error);
        }
        destroy(p.device);
        return false;
    }
    if (a.getCurrentInput) {
        ULONG inColor = 0, inWidth = 0, inHeight = 0;
        BOOL inInterlaced = FALSE;
        double nativeFps = 0, grabFps = 0;
        if (a.getCurrentInput(p.device.handle, &inColor, &inWidth, &inHeight, &inInterlaced, &nativeFps, &grabFps) == 0)
            log::info("qcap", std::format("input signal 0x{:08X} {}x{} interlaced={} nativeFps={:.3f} grabFps={:.3f}",
                                          uint32_t(inColor), inWidth, inHeight, inInterlaced ? 1 : 0, nativeFps, grabFps));
    }
    // Low latency: no SDK-side scaling, frame skipping or frame averaging, and no
    // deinterlacing buffer on a progressive input. These are the only places QCAP
    // can hold a frame back before the preview callback runs.
    if (a.setPreviewProperty) {
        const LONG rc = a.setPreviewProperty(p.device.handle, 0, 0, 0);
        log::info("qcap", std::format("preview property downscale=0 skip=0 average=0 rc={}", rc));
    }
    if (a.setDeinterlace) a.setDeinterlace(p.device.handle, FALSE);

    if (audio) {
        ULONG channels = 0, bits = 0, rate = 0;
        if (a.getAudioFormat(p.device.handle, &channels, &bits, &rate) == 0) {
            p.audio.channels = channels;
            p.audio.bitsPerSample = bits;
            p.audio.sampleRate = rate;
        }
        if (!p.audio.channels && a.getAudioInputFormat && a.getAudioInputFormat(p.device.handle, &channels, &bits, &rate) == 0) {
            p.audio.channels = channels;
            p.audio.bitsPerSample = bits;
            p.audio.sampleRate = rate;
        }
    }

    p.key.assign(key);
    p.width = uint32_t(width);
    p.height = uint32_t(height);
    p.stride = uint32_t(width) * 2;
    p.bytes = size_t(p.stride) * p.height;
    p.duration100ns = frameDuration(negotiated);
    {
        std::lock_guard lock(p.mutex);
        p.configured = true;
    }
    setLastError(std::wstring());
    log::info("qcap", std::format("configured device={} index={} extent={}x{} yuy2 stride={} bytes={} fps={:.3f} audio={}ch/{}bit/{}Hz lowLatency=1",
                                  narrow(target.name), target.index, p.width, p.height, p.stride, p.bytes, negotiated,
                                  p.audio.channels, p.audio.bitsPerSample, p.audio.sampleRate));
    return true;
}

Frame Capture::contract() const {
    const auto& p = *p_;
    Frame frame;
    frame.data = nullptr;
    frame.bytes = p.bytes;
    frame.width = p.width;
    frame.height = p.height;
    frame.stride = p.stride;
    frame.pts100ns = 0;
    frame.duration100ns = p.duration100ns;
    return frame;
}

AudioFormat Capture::audioFormat() const { return p_->audio; }

bool Capture::start(std::function<void(const Frame&)> video, std::function<void(const void*, size_t, int64_t)> audio) {
    auto& p = *p_;
    if (!p.configured || (!p.device.handle && !Impl::validAmeHandle(p.ameVideo))) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 设备尚未配置";
        return false;
    }
    auto& a = api();
    {
        std::lock_guard lock(p.mutex);
        p.error.clear();
        p.reopen = false;
    }
    p.onVideo = std::move(video);
    p.onAudio = std::move(audio);
    p.resetTimeline();
    if (Impl::validAmeHandle(p.ameVideo)) {
        const auto startTicks=Impl::now100ns();
        p.delivering.store(true,std::memory_order_release);
        bool ok=ameApi().run(p.ameVideo);
        if(ok && Impl::validAmeHandle(p.ameAudio)) {
            p.ameAudioOffset=Impl::now100ns()-startTicks;
            ok=ameApi().run(p.ameAudio);
        }
        if(!ok){stop();p.error=L"AMESDK 无法启动已选输入";setLastError(p.error);return false;}
        p.running=true;g_active=true;
        p.ameMonitor=std::jthread([&p](std::stop_token stop){p.watchAme(stop);});
        log::info("amesdk",std::format("PF_BUFFER_CALLBACK {}x{} @ {:.3f} audio={} mailbox=1",
            p.width,p.height,1e7/p.duration100ns,Impl::validAmeHandle(p.ameAudio)));
        return true;
    }
    if (a.registerFormat) a.registerFormat(p.device.handle, &Impl::formatThunk, &p);
    if (a.registerVideo(p.device.handle, &Impl::videoThunk, &p) != 0) {
        std::lock_guard lock(p.mutex);
        p.error = L"QCAP 无法注册视频回调";
        setLastError(p.error);
        return false;
    }
    if (p.wantsAudio && a.registerAudio(p.device.handle, &Impl::audioThunk, &p) != 0) {
        log::warn("qcap-audio", "QCAP audio callback registration failed; video continues");
        p.wantsAudio = false;
    }
    p.delivering.store(true, std::memory_order_release);
    const LONG rc = a.run(p.device.handle);
    if (rc != 0) {
        p.delivering.store(false, std::memory_order_release);
        std::lock_guard lock(p.mutex);
        p.error = std::format(L"QCAP 启动采集失败（QCAP_RUN 代码 {}）", rc);
        setLastError(p.error);
        return false;
    }
    {
        std::lock_guard lock(p.mutex);
        p.running = true;
    }
    g_active = true;
    setLastError(std::wstring());
    log::info("qcap", std::format("capture started {}x{} fps={:.3f} audio={} mailbox=1 lowLatency=1",
                                  p.width, p.height, 1e7 / double(p.duration100ns ? p.duration100ns : 1), p.wantsAudio ? 1 : 0));
    return true;
}

void Capture::stop() noexcept {
    auto& p = *p_;
    p.delivering.store(false, std::memory_order_release);
    {
        std::lock_guard lock(p.mutex);
        p.running = false;
    }
    auto& a = api();
    bool wasOpen = false;
    if(Impl::validAmeHandle(p.ameVideo) || Impl::validAmeHandle(p.ameAudio)) {
        if(p.ameMonitor.joinable()){p.ameMonitor.request_stop();p.ameMonitor.join();}
        for(auto h:{p.ameAudio,p.ameVideo}) if(Impl::validAmeHandle(h)) ameApi().stop(h);
        for(auto h:{p.ameAudio,p.ameVideo}) if(Impl::validAmeHandle(h)) ameApi().destroy(h);
        while(p.inFlight.load(std::memory_order_acquire)) std::this_thread::yield();
        p.ameAudio=p.ameVideo=Impl::invalidAmeHandle;
    }
    if (p.device.handle && a.ready) {
        wasOpen = true;
        // Detach first, then stop: no callback may observe a half-torn state and
        // none may still be running once stop() returns to the caller.
        if (a.registerVideo) a.registerVideo(p.device.handle, nullptr, nullptr);
        if (a.registerAudio) a.registerAudio(p.device.handle, nullptr, nullptr);
        if (a.registerFormat) a.registerFormat(p.device.handle, nullptr, nullptr);
        if (a.halt) a.halt(p.device.handle);
        // QCAP_STOP joins its worker, but a callback that was already entered can
        // still be finishing on another thread. Wait until two consecutive checks
        // see no in-flight callback before the device handle is destroyed.
        for (int settle = 0; settle < 50; ++settle) {
            while (p.inFlight.load(std::memory_order_acquire) > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (p.inFlight.load(std::memory_order_acquire) == 0) break;
        }
        destroy(p.device);
    }
    {
        p.onVideo = {};
        p.onAudio = {};
        std::lock_guard lock(p.mutex);
        p.configured = false;
    }
    if (wasOpen && g_frames.load()) {
        log::info("qcap", std::format("capture stopped frames={} callbackIntervalMs={:.3f} arrivalJitterMs={:.3f} callbackWorkMs={:.3f} rawClockOffsetMs={:.3f} relativeClockOffsetMs={:.3f} clockBreaks={} (offsets include clock drift; not queue depth)",
                                      g_frames.load(), g_intervalMs.load(), g_jitterMs.load(), g_callbackMs.load(), g_clockOffsetMs.load(), g_relativeOffsetMs.load(), g_clockBreaks.load()));
    }
    g_active = false;
}

bool Capture::needsReopen() const {
    const auto& p = *p_;
    std::lock_guard lock(p.mutex);
    return p.reopen;
}

std::wstring Capture::error() const {
    const auto& p = *p_;
    std::lock_guard lock(p.mutex);
    return p.error;
}

} // namespace veyra::source::qcap
