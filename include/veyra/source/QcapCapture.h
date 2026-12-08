#pragma once
// QCAP's callback memory is borrowed. Deliver must synchronously copy it to
// Veyra's bounded frame/audio buffers before returning. No GPUDirect contract.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace veyra::source::qcap {
bool isPath(std::wstring_view);
void setNativeCapturePreference(bool);
bool nativeCapturePreference();
bool runtimeAvailable(std::wstring* detail=nullptr);
std::wstring statusText();
struct Device { std::wstring name,path; };
std::vector<Device> devices();
struct Mode { uint32_t width=0,height=0; double fps=0; std::wstring key; };
std::vector<Mode> modes(std::wstring_view path);
struct Frame {
    const uint8_t* data=nullptr;
    size_t bytes=0;
    uint32_t width=0,height=0,stride=0;
    int64_t pts100ns=0,duration100ns=0;
    bool discontinuity=false;
};
struct AudioFormat { uint32_t channels=0,bitsPerSample=0,sampleRate=0; };
class Capture {
public:
    Capture();
    ~Capture();
    Capture(const Capture&)=delete;
    Capture& operator=(const Capture&)=delete;
    bool configure(std::wstring_view path,std::wstring_view modeKey,bool audio);
    Frame contract()const;
    AudioFormat audioFormat()const;
    bool start(std::function<void(const Frame&)> video,
               std::function<void(const void*,size_t,int64_t)> audio={});
    void stop()noexcept;
    bool needsReopen()const;
    std::wstring error()const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
}
