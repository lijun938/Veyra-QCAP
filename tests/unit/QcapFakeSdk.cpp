// Deterministic ABI fixture: never loads a vendor driver or capture device.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
using Callback=ULONG(__cdecl*)(void*,double,BYTE*,ULONG,void*);
using FormatCallback=ULONG(__cdecl*)(void*,ULONG,ULONG,ULONG,ULONG,BOOL,double,double,ULONG,ULONG,ULONG,void*);
struct Device {
    std::atomic<Callback> video{nullptr},audio{nullptr};
    std::atomic<FormatCallback> format{nullptr};
    void *videoUser=nullptr,*audioUser=nullptr,*formatUser=nullptr;
    std::atomic<bool> running{false};
    std::thread worker;
    double outputFps=120;
};
static std::atomic<double> inputFps{120};
static bool flag(const wchar_t* name){return GetEnvironmentVariableW(name,nullptr,0)>0;}
static void event(const char* text){
    wchar_t path[32768];if(!GetEnvironmentVariableW(L"QCAP_FAKE_LOG",path,32768))return;
    HANDLE f=CreateFileW(path,FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(f!=INVALID_HANDLE_VALUE){DWORD n=0;WriteFile(f,text,DWORD(std::strlen(text)),&n,nullptr);CloseHandle(f);}
}
#define API extern "C" __declspec(dllexport) ULONG __cdecl
API QCAP_TEST_SET_INPUT(double fps){inputFps=fps;return 0;}
API QCAP_GET_VERSION(ULONG* major,ULONG* minor){*major=203;*minor=3;return 0;}
API QCAP_DEVICE_ENUMERATION(uint64_t** v,ULONG* nv,uint64_t** ve,ULONG* nve,uint64_t** a,ULONG* na,uint64_t** ae,ULONG* nae,ULONG){
    static uint64_t name=0x5343071000504349ULL;*v=&name;*nv=1;*ve=nullptr;*nve=0;*a=&name;*na=1;*ae=nullptr;*nae=0;return 0;
}
API QCAP_CREATE(char*,UINT,HWND,void** out,BOOL,BOOL){event("CREATE\n");*out=new Device;return 0;}
API QCAP_GET_VIDEO_COUNT_OF_SUPPORT_OUTPUT_FORMATS(void*,ULONG* count){*count=flag(L"QCAP_FAKE_DYNAMIC")?3:2;return 0;}
API QCAP_GET_VIDEO_SUPPORT_OUTPUT_FORMAT(void*,UINT index,ULONG* color,ULONG* w,ULONG* h,BOOL* interlaced,double* fps){
    *color=index==1?0x3231564E:0x32595559;*w=4;*h=2;*interlaced=flag(L"QCAP_FAKE_INTERLACED");*fps=index==2?60:120;return 0;
}
API QCAP_SET_VIDEO_DEFAULT_OUTPUT_FORMAT(void* raw,ULONG color,ULONG w,ULONG h,BOOL interlaced,double fps){if(color!=0x32595559||w!=4||h!=2||interlaced||(fps!=120&&fps!=60))return 5;static_cast<Device*>(raw)->outputFps=fps;return 0;}
API QCAP_GET_VIDEO_DEFAULT_OUTPUT_FORMAT(void* raw,ULONG* color,ULONG* w,ULONG* h,BOOL* interlaced,double* fps){
    *color=flag(L"QCAP_FAKE_WRONG_OUTPUT")?0x3231564E:0x32595559;*w=4;*h=2;*interlaced=FALSE;*fps=static_cast<Device*>(raw)->outputFps;return 0;
}
API QCAP_GET_VIDEO_CURRENT_INPUT_FORMAT_EX(void* raw,ULONG* color,ULONG* w,ULONG* h,BOOL* interlaced,double* native,double* grab){*color=0x32595559;*w=4;*h=2;*interlaced=FALSE;*native=inputFps.load();*grab=flag(L"QCAP_FAKE_STALE_GRAB")?static_cast<Device*>(raw)->outputFps:*native;return 0;}
API QCAP_GET_AUDIO_DEFAULT_OUTPUT_FORMAT(void*,ULONG* channels,ULONG* bits,ULONG* rate){*channels=2;*bits=16;*rate=48000;return 0;}
API QCAP_GET_AUDIO_CURRENT_INPUT_FORMAT(void* d,ULONG* c,ULONG* b,ULONG* r){return QCAP_GET_AUDIO_DEFAULT_OUTPUT_FORMAT(d,c,b,r);}
API QCAP_REGISTER_VIDEO_PREVIEW_CALLBACK(void* raw,Callback cb,void* user){auto& d=*static_cast<Device*>(raw);if(cb)d.videoUser=user;d.video=cb;return 0;}
API QCAP_REGISTER_AUDIO_PREVIEW_CALLBACK(void* raw,Callback cb,void* user){auto& d=*static_cast<Device*>(raw);if(cb)d.audioUser=user;d.audio=cb;return 0;}
API QCAP_REGISTER_FORMAT_CHANGED_CALLBACK_EX(void* raw,FormatCallback cb,void* user){auto& d=*static_cast<Device*>(raw);if(cb)d.formatUser=user;d.format=cb;return 0;}
API QCAP_RUN(void* raw){
    event("RUN\n");if(flag(L"QCAP_FAKE_RUN_FAIL"))return 1;
    auto& d=*static_cast<Device*>(raw);d.running=true;
    d.worker=std::thread([&d]{
        BYTE pixels[16]={16,128,16,128},pcm[16]={};
        unsigned frame=0;double reported=-1;
        while(d.running){
            auto v=d.video.load();auto a=d.audio.load();
            const double current=inputFps.load();
            if(current!=reported){reported=current;if(auto cb=d.format.load())cb(&d,2,0,4,2,FALSE,current,flag(L"QCAP_FAKE_STALE_GRAB")?d.outputFps:current,2,16,48000,d.formatUser);}
            if(v){
                // QCAP posts empty callbacks at stream boundaries; the backend must
                // ignore them instead of treating them as a layout error.
                if(flag(L"QCAP_FAKE_EMPTY_FRAME")&&(frame%2))v(&d,double(frame)/d.outputFps,nullptr,0,d.videoUser);
                else v(&d,double(frame)/d.outputFps,pixels,flag(L"QCAP_FAKE_SHORT_FRAME")?15:16,d.videoUser);
            }
            if(a)a(&d,double(frame)/d.outputFps,pcm,16,d.audioUser);
            ++frame;Sleep(4);
        }
    });return 0;
}
API QCAP_STOP(void* raw){event("STOP\n");auto& d=*static_cast<Device*>(raw);d.running=false;if(d.worker.joinable())d.worker.join();return 0;}
API QCAP_DESTROY(void* raw){event("DESTROY\n");auto* d=static_cast<Device*>(raw);d->running=false;if(d->worker.joinable())d->worker.join();delete d;return 0;}
