#include <windows.h>
#include <atomic>
#include <thread>
#include <array>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <chrono>
using CB=BOOL (WINAPI*)(double,BYTE*,ULONG,BOOL,void*);
struct Device{CB cb{};void* user{};std::thread thread;std::atomic<bool> running{false};double fps{};ULONG width{},height{};};
static Device devices[3];
static std::atomic<unsigned> nativeRate{GetEnvironmentVariableW(L"AME_TEST_120",nullptr,0)>0?120u:60u};
#define API extern "C" __declspec(dllexport)
API void TEST_INPUT(unsigned rate){nativeRate=rate;}
API ULONG WINAPI AMESDK_CREATE(char* name,UINT,ULONG,HWND,CB cb,void* user,HWND,CB,void*,HWND,CB,void*,HWND,CB,void*){
  unsigned h=strstr(name,"WaveIn")?1:0;auto& d=devices[h];if(d.cb)return 0x80000001UL; d.cb=cb;d.user=user;return h;
}
API BOOL WINAPI AMESDK_STOP(ULONG h){auto& d=devices[h];d.running=false;if(d.thread.joinable())d.thread.join();return TRUE;}
API BOOL WINAPI AMESDK_DESTROY(ULONG h){AMESDK_STOP(h);devices[h].cb=nullptr;return TRUE;}
API BOOL WINAPI AMESDK_GET_CUSTOM_PROPERTY(ULONG,ULONG id,ULONG* v){
 if(id==230)*v=nativeRate?1:0;else if(id==210)*v=(640ul<<16)|480;
 else if(id==223)*v=0;else if(id==208)*v=nativeRate;else if(id==241)*v=1;else return FALSE;return TRUE;
}
API BOOL setVideo(ULONG h,ULONG c,ULONG w,ULONG ht,ULONG bits,double fps){if(c!=0x32595559||bits!=16)return FALSE;auto& d=devices[h];d.width=w;d.height=ht;d.fps=fps;return TRUE;}
API BOOL getVideo(ULONG h,ULONG*c,ULONG*w,ULONG*ht,ULONG*b,double*fps){auto& d=devices[h];*c=0x32595559;*w=d.width;*ht=d.height;*b=16;*fps=d.fps;return TRUE;}
API BOOL setAudio(ULONG,ULONG ch,ULONG b,ULONG hz){return ch==2&&b==16&&hz==48000;}
API BOOL getAudio(ULONG,ULONG*c,ULONG*b,ULONG*r){*c=2;*b=16;*r=48000;return TRUE;}
API BOOL WINAPI AMESDK_RUN(ULONG h){auto& d=devices[h];d.running=true;d.thread=std::thread([h,&d]{
 const double fps=h==0?d.fps:60;std::vector<BYTE> data(h==0?d.width*d.height*2:3200,128);auto start=std::chrono::steady_clock::now();
 unsigned unique=30;char* env=nullptr;size_t len=0;if(!_dupenv_s(&env,&len,"AME_TEST_CONTENT")&&env){unique=std::max(1,atoi(env));free(env);}
 for(unsigned i=0;d.running;++i){auto id=unsigned(i*unique/fps);if(h==0)for(size_t j=0;j<data.size();j+=2)data[j]=BYTE(16+((j/2+id*17)%219));
 d.cb(i/fps,data.data(),ULONG(data.size()),TRUE,d.user);std::this_thread::sleep_until(start+std::chrono::microseconds((long long)((i+1)*1e6/fps)));}});return TRUE;}
