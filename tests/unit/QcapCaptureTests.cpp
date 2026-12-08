#include "veyra/source/QcapCapture.h"
#include <windows.h>
#include "../../src/engine/AmeFgPolicy.h"
#include "veyra/engine/ContentDedup.h"
#include "veyra/source/CaptureCardSource.h"
#include <cmath>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
using namespace veyra::source;
int main(){
    unsigned checks=0,failures=0;
    auto check=[&](bool ok,const char* name){++checks;if(!ok){++failures;std::cerr<<"FAIL: "<<name<<'\n';}};
    auto wait=[&](auto predicate){for(unsigned i=0;i<100;++i){if(predicate())return true;std::this_thread::sleep_for(std::chrono::milliseconds(5));}return false;};
    check(!qcap::nativeCapturePreference(),"native capture defaults off");
    check(qcap::isPath(L"qcap://SC0710/0"),"QCAP path recognized");
    check(!qcap::isPath(L"qcap://SC0710/0garbage"),"malformed device index rejected");
    check(!qcap::isPath(L"qcap://SC0710/4294967296"),"overflow device index rejected");
    check(!qcap::isPath(L"decklink://0"),"other backend not claimed");
    const auto devices=qcap::devices();check(devices.size()==1,"enumerates fixture device");
    const auto modes=qcap::modes(L"qcap://SC0710/0");
    check(modes.size()==1,"only progressive YUY2 advertised");
    if(modes.empty())return 1;
    std::atomic<unsigned> video{0},audio{0};
    std::atomic<bool> layoutOk{true},timestampOk{true};
    {
        qcap::Capture capture;
        check(!capture.configure(L"qcap://SC0710/0",L"qcap:yuy2:999:999:83333",true),"stale mode key rejected");
        check(capture.configure(L"qcap://SC0710/0",modes[0].key,true),"configure succeeds");
        const auto c=capture.contract();const auto a=capture.audioFormat();
        check(c.data==nullptr&&c.width==4&&c.height==2&&c.stride==8&&c.bytes==16,"exact borrowed-buffer contract");
        check(a.channels==2&&a.bitsPerSample==16&&a.sampleRate==48000,"PCM uses queried format");
        check(video==0,"configure does not start capture");
        check(capture.start([&](const qcap::Frame& f){if(!f.data||f.bytes!=16||f.stride!=8)layoutOk=false;if(f.pts100ns<0||f.duration100ns<=0)timestampOk=false;++video;},[&](const void* data,size_t bytes,int64_t pts){if(!data||bytes%4||pts<0)layoutOk=false;++audio;}),"start succeeds");
        check(wait([&]{return video>=3&&audio>=3;}),"video and PCM delivered");
        capture.stop();const auto stopped=video.load();std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(video==stopped,"stop joins callbacks before returning");
        check(layoutOk&&timestampOk,"valid pixels and shared native timeline");
        capture.stop();check(!capture.needsReopen(),"normal stop is idempotent");
    }
    SetEnvironmentVariableW(L"QCAP_FAKE_SHORT_FRAME",L"1");
    {
        qcap::Capture capture;video=0;
        check(capture.configure(L"qcap://SC0710/0",modes[0].key,false),"short-frame fixture configures");
        capture.start([&](const qcap::Frame&){++video;});
        check(wait([&]{return capture.needsReopen();}),"invalid frame size requests reopen");
        check(video==0&&!capture.error().empty(),"invalid frame never reaches renderer");capture.stop();
    }
    SetEnvironmentVariableW(L"QCAP_FAKE_SHORT_FRAME",nullptr);
    SetEnvironmentVariableW(L"QCAP_FAKE_EMPTY_FRAME",L"1");
    {
        qcap::Capture capture;video=0;
        check(capture.configure(L"qcap://SC0710/0",modes[0].key,false),"empty-callback fixture configures");
        unsigned oversized=0;
        check(capture.start([&](const qcap::Frame& f){if(f.bytes!=16)++oversized;++video;}),"empty callback is not a start error");
        check(wait([&]{return video>=3;}),"real frames still delivered beside empty callbacks");
        check(!oversized&&video>0&&!capture.needsReopen()&&capture.error().empty(),"zero-length callback ignored, not a layout error");
        capture.stop();
    }
    SetEnvironmentVariableW(L"QCAP_FAKE_EMPTY_FRAME",nullptr);
    SetEnvironmentVariableW(L"QCAP_FAKE_WRONG_OUTPUT",L"1");
    {qcap::Capture capture;check(!capture.configure(L"qcap://SC0710/0",modes[0].key,false),"SDK output readback mismatch rejected");}
    SetEnvironmentVariableW(L"QCAP_FAKE_WRONG_OUTPUT",nullptr);
    SetEnvironmentVariableW(L"QCAP_FAKE_INTERLACED",L"1");
    check(qcap::modes(L"qcap://SC0710/0").empty(),"interlaced modes excluded");
    SetEnvironmentVariableW(L"QCAP_FAKE_INTERLACED",nullptr);
    SetEnvironmentVariableW(L"QCAP_FAKE_RUN_FAIL",L"1");
    {qcap::Capture capture;check(capture.configure(L"qcap://SC0710/0",modes[0].key,false),"run-fail fixture configures");check(!capture.start([](const qcap::Frame&){}),"RUN failure propagated");capture.stop();}
    SetEnvironmentVariableW(L"QCAP_FAKE_RUN_FAIL",nullptr);

    SetEnvironmentVariableW(L"QCAP_FAKE_DYNAMIC",L"1");
    SetEnvironmentVariableW(L"QCAP_FAKE_STALE_GRAB",L"1");
    using SetInput=ULONG(__cdecl*)(double);
    auto setInput=reinterpret_cast<SetInput>(GetProcAddress(GetModuleHandleW(L"QCAP.X64.dll"),"QCAP_TEST_SET_INPUT"));
    check(setInput!=nullptr,"dynamic fixture export available");
    if(setInput){
        setInput(119.88);
        {
            qcap::Capture capture;video=0;
            check(capture.configure(L"qcap://SC0710/0",modes[0].key,false),"fractional input fixture configures");
            capture.start([&](const qcap::Frame&){++video;});
            check(wait([&]{return video>=3;}),"fractional input produces frames");
            check(!capture.needsReopen(),"119.88 and nominal 120 do not trigger reconnect loop");
            setInput(59.94);
            check(wait([&]{return capture.needsReopen();}),"120 to 60 change requests renegotiation");
            capture.stop();
        }
        for(double fps:{59.94,119.88,60.0,120.0}){
            setInput(fps);qcap::Capture capture;
            const bool configured=capture.configure(L"qcap://SC0710/0",L"qcap:auto",false);
            check(configured,"auto selects current input mode");
            if(configured)check(std::abs(1e7/capture.contract().duration100ns-fps)/fps<0.002,"auto contract follows current input rate family");
        }
        setInput(0);
        {qcap::Capture capture;check(!capture.configure(L"qcap://SC0710/0",L"qcap:auto",false),"no signal waits instead of selecting stale output");}
        setInput(47);
        {qcap::Capture capture;check(!capture.configure(L"qcap://SC0710/0",L"qcap:auto",false),"unsupported input does not silently select another rate");}
        qcap::setNativeCapturePreference(true);
        setInput(59.94);
        {
            const CaptureDevice card{L"SC0710", L"qcap://SC0710/0"};
            const auto list = CaptureCardSource::formatsByPath(card.path);
            const auto* option = selectCapturePixelFormat(list, L"auto", L"auto", L"qcap:auto");
            check(option && option->supported && option->automatic, "format picker exposes auto follow");
            CaptureCardSource input;
            SourceOpenDesc request;
            request.path = CaptureCardSource::makeCapturePath(0,card,option ? option->index : 0,
                kCaptureAudioDisabled,nullptr,0,120,L"qcap:auto");
            bool opened = input.open(request);
            check(opened, "first menu open tolerates old 120 FPS override");
            if (opened) {
                bool first = true;
                for (double signal : {59.94,119.88,60.0}) {
                    if (!first) {
                        setInput(signal);
                        check(wait([&]{veyra::pipeline::FramePacket p; const AVFrame* f = nullptr; return input.tryRead(p,&f)==SourceReadStatus::Error;}), "input change detected without a manual selection");
                        check(input.reconnect(1,0,0), "menu/game reconnect succeeds");
                    }
                    first = false;
                    veyra::pipeline::FramePacket packet; const AVFrame* frame = nullptr;
                    check(wait([&]{return input.tryRead(packet,&frame)==SourceReadStatus::Frame;}),
                          "fresh frame received for this HDMI rate");
                    check(std::abs(input.info().averageFps-signal)/signal<0.002 &&
                          !packet.duration.isUnknown() && std::abs(1e7/packet.duration.to100ns()-signal)/signal<0.002,
                          "negotiated metadata and delivered frame match HDMI rate");
                }
            }
            input.close();
        }
        setInput(120);qcap::setNativeCapturePreference(true);
        CaptureCardSource source;
        SourceOpenDesc desc;
        desc.path=CaptureCardSource::makeCapturePath(0,CaptureDevice{L"SC0710",L"qcap://SC0710/0"},0,kCaptureAudioDisabled,nullptr,0,120,modes[0].key);
        check(source.open(desc),"real source opens saved 120 Hz selection");
        for(double fps:{59.94,119.88,60.0,120.0}){
            setInput(fps);
            const bool reopened=source.reconnect(1,0,0);
            check(reopened,"real source reconnect follows input despite saved fps/key");
            if(reopened){
                check(std::abs(source.info().averageFps-fps)/fps<0.002,"source metadata updates to new fps");
                veyra::pipeline::FramePacket packet;const AVFrame* frame=nullptr;
                check(wait([&]{return source.tryRead(packet,&frame)==SourceReadStatus::Frame;}),"new mode delivers frame through mailbox");
                check(!packet.duration.isUnknown()&&std::abs(1e7/packet.duration.to100ns()-fps)/fps<0.002,"packet duration follows new mode");
            }
        }
        setInput(0);
        check(!source.reconnect(1,0,0),"signal loss does not claim successful reconnect");
        setInput(59.94);
        check(source.reconnect(1,0,0),"signal return recovers automatically after a failed retry");
        check(std::abs(source.info().averageFps-60)<0.01,"recovered contract uses new input rate");
        source.close();qcap::setNativeCapturePreference(false);setInput(120);
    }
        qcap::setNativeCapturePreference(true);
        {
            const CaptureDevice card{L"SC0710",L"qcap://SC0710/0"};
            const auto options=CaptureCardSource::formatsByPath(card.path);
            const auto* mode=selectCapturePixelFormat(options,L"auto",L"auto",L"ame:auto");
            check(mode && mode->automatic,"AMESDK visible in real format picker");
            CaptureCardSource input;
            SourceOpenDesc desc;
            desc.path=CaptureCardSource::makeCapturePath(0,card,0,kCaptureAudioDisabled,nullptr,0,120,L"ame:auto");
            bool ok=input.open(desc);
            check(ok,"AMESDK opens with saved 120 override on 59.94 source");
            auto api=GetModuleHandleW(L"AMESDK.X64.DLL");
            auto rate=api?reinterpret_cast<void(*)(unsigned)>(GetProcAddress(api,"TEST_INPUT")):nullptr;
            check(rate!=nullptr,"private AMESDK fixture loaded");
            if(ok && rate){
                for(auto hz:{60u,120u,60u}){
                    if(input.info().averageFps<hz-1 || input.info().averageFps>hz+1){
                        rate(hz);
                        veyra::pipeline::FramePacket pkt; const AVFrame* frame=nullptr;
                        check(wait([&]{return input.tryRead(pkt,&frame)==SourceReadStatus::Error;}),"native HDMI change detected");
                        check(input.reconnect(1,0,0),"reconnect retains AMESDK backend");
                    }
                    check(input.info().videoDecodePath=="amesdk" && std::abs(input.info().averageFps-hz/1.001)<0.02,"correct native frame rate and backend");
                    veyra::pipeline::FramePacket pkt;const AVFrame* frame=nullptr;
                    check(wait([&]{return input.tryRead(pkt,&frame)==SourceReadStatus::Frame;}),"video packet in common engine mailbox");
                }
            }
            input.close();
            qcap::Capture cap;std::atomic<unsigned> pcm{},pictures{};
            ok=cap.configure(card.path,L"ame:auto",true);check(ok,"embedded PCM configures");
            if(ok){check(cap.start([&](const auto&){++pictures;},[&](const void*,size_t n,int64_t pts){if(n&&pts>=0)++pcm;}),"direct video and audio run");
                check(wait([&]{return pcm>=2&&pictures>=2;}),"both callbacks receive samples");}
            cap.stop();
        }
        {
            using veyra::engine::AmeFgPolicy;
            for (auto unique:{30u,120u}){
                veyra::engine::ContentDedup dedup;AmeFgPolicy policy;AmeFgPolicy::Choice choice{};
                unsigned kept=0;
                for(unsigned i=0;i<900;++i){
                    uint64_t id=10+i/(120/unique);int64_t pts=(i+1)*83417LL;
                    auto d=dedup.observe(&id,pts,83417,i==0,0,i+1,false);
                    kept+=d.keep;
                    if(d.keep) choice=policy.update(dedup.contentFps(),120,4,i==0);
                }
                check(kept==(unique==30?225u:900u),"one accepted frame per changing picture at 120 Hz");
                std::cout<<"AME policy content="<<dedup.contentFps()<<" target=120 bypass="<<choice.bypass<<" multiplier="<<(choice.bypass?1:choice.multiplier)<<"\\n";
                check(unique==30?(!choice.bypass&&choice.multiplier==4):choice.bypass,"30-in-120 interpolated, native 120 bypasses");
                check(!policy.update(119.88,240,4,false).bypass,"240 Hz target retains interpolation for Apex");
                check(!policy.update(119.88,120,4,true).bypass,"reset requires new confirmation");
            }
        }

    qcap::setNativeCapturePreference(false);
    SetEnvironmentVariableW(L"QCAP_FAKE_DYNAMIC",nullptr);
    SetEnvironmentVariableW(L"QCAP_FAKE_STALE_GRAB",nullptr);
    std::cout<<checks<<" checks, "<<failures<<" failures\n";return failures?1:0;
}
