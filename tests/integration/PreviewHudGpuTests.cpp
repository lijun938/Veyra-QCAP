// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/engine/PreviewHudPass.h"
#include "../../src/ui/PreviewHudRenderer.h"
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QThread>
#include <dxgi1_6.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace veyra::engine;
using Microsoft::WRL::ComPtr;
namespace {
void require(bool ok,const char* why){
    if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}
}
template<typename F>
void until(F done,const char* why) {
    QElapsedTimer timer;timer.start();
    while(!done()&&timer.elapsed()<3500) {
        QCoreApplication::processEvents();
        QThread::msleep(4);
    }
    require(done(),why);
}
ComPtr<ID3D12Resource> texture(ID3D12Device* d,DXGI_FORMAT format) {
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width=128;desc.Height=72;desc.DepthOrArraySize=1;desc.MipLevels=1;
    desc.Format=format;desc.SampleDesc.Count=1;desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> out;
    require(SUCCEEDED(d->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
        D3D12_RESOURCE_STATE_RENDER_TARGET,nullptr,IID_PPV_ARGS(&out))),"create video target");
    return out;
}
void composite(ID3D12Device* d,ID3D12CommandQueue* queue,DXGI_FORMAT format,const PreviewHud::Frame& hud) {
    auto target=texture(d,format);
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;hd.NumDescriptors=1;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    require(SUCCEEDED(d->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&rtvHeap))),"RTV heap");
    const auto rtv=rtvHeap->GetCPUDescriptorHandleForHeapStart();
    d->CreateRenderTargetView(target.Get(),nullptr,rtv);
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    require(SUCCEEDED(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator))),"allocator");
    require(SUCCEEDED(d->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list))),"list");
    const float blue[4]{0,0,0.25f,1};
    list->ClearRenderTargetView(rtv,blue,0,nullptr);
    PreviewHudPass pass;
    require(pass.prepare(d,format,1),"compile HUD pipeline");
    require(pass.draw(d,list.Get(),target.Get(),rtv,hud,0,false),"compose HUD");
    auto desc=target->GetDesc();
    UINT64 size=0;D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    d->GetCopyableFootprints(&desc,0,1,0,&fp,nullptr,nullptr,&size);
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};bd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width=size;bd.Height=1;bd.DepthOrArraySize=1;bd.MipLevels=1;bd.SampleDesc.Count=1;
    bd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> read;
    require(SUCCEEDED(d->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&read))),"test readback");
    D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition={target.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1,&barrier);
    D3D12_TEXTURE_COPY_LOCATION dst{read.Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};dst.PlacedFootprint=fp;
    D3D12_TEXTURE_COPY_LOCATION src{target.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
    require(SUCCEEDED(list->Close()),"close list");
    ID3D12CommandList* lists[]{list.Get()};queue->ExecuteCommandLists(1,lists);
    ComPtr<ID3D12Fence> fence;
    require(SUCCEEDED(d->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence))),"fence");
    require(SUCCEEDED(queue->Signal(fence.Get(),1)),"signal");
    const HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    require(event&&SUCCEEDED(fence->SetEventOnCompletion(1,event))&&WaitForSingleObject(event,3000)==WAIT_OBJECT_0,"complete draw");
    CloseHandle(event);
    void* memory=nullptr;
    require(SUCCEEDED(read->Map(0,nullptr,&memory)),"map pixels");
    const auto* bytes=static_cast<const uint8_t*>(memory);
    const auto* outside=bytes+4*(110)+fp.Footprint.RowPitch*60;
    const auto* inside=bytes+4*(24)+fp.Footprint.RowPitch*20;
    if(format==DXGI_FORMAT_R8G8B8A8_UNORM){
        require(outside[0]==0&&outside[1]==0&&outside[2]==64&&outside[3]==255,"clean SDR pixel unchanged");
        require(std::abs(int(inside[0])-128)<=2&&inside[1]==0&&
            std::abs(int(inside[2])-32)<=2&&inside[3]==255,"SDR premultiplied blend");
    }else{
        uint32_t a=0,b=0;std::memcpy(&a,inside,4);std::memcpy(&b,outside,4);
        require((b&1023u)==0&&((b>>20)&1023u)==256u,"clean HDR10 pixel unchanged");
        require((a&1023u)>300u&&(a&1023u)<650u&&((a>>30)&3u)==3,"HDR10 linear-light composition");
    }
    read->Unmap(0,nullptr);
}
}
int main(int argc,char** argv){
    QGuiApplication app(argc,argv);
    if(app.arguments().contains("--software"))QQuickWindow::setSceneGraphBackend("software");
    else QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D12);
    ComPtr<IDXGIFactory4> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))),"DXGI factory");
    ComPtr<IDXGIAdapter> warp;
    if(!app.arguments().contains("--hardware"))require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))),"WARP adapter");
    auto surface=std::make_shared<PreviewHud::Surface>();
    require(SUCCEEDED(D3D12CreateDevice(warp.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&surface->device))),"D3D12 device");
    surface->width=128;surface->height=72;
    D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    require(SUCCEEDED(surface->device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue))),"graphics queue");
    QTemporaryDir dir;
    require(dir.isValid(),"fixture directory");
    QFile qml(dir.filePath("Hud.qml"));
    require(qml.open(QIODevice::WriteOnly),"fixture HUD");
    qml.write(R"(
import QtQuick
Item {
    readonly property int hudApiVersion: 1
    property var hudState: ({})
    readonly property bool hasContent: hudState.active === true && hudState.show !== false
    Rectangle { x:16; y:12; width:30; height:24; visible:parent.hasContent; color: "#80ff0000" }
}
)");
    qml.close();
    const auto path=QUrl::fromLocalFile(qml.fileName());
    PreviewHud state;
    state.surface.store(surface);
    veyra::ui::PreviewHudRenderer hud(state);
    hud.setState(path,{{"active",true}});
    until([&]{return bool(state.frame.load());},"offscreen texture published");
    const auto frame=state.frame.load();
    require(frame->bounds.right<110&&frame->bounds.bottom<60,"composite region stays around the HUD");
    composite(surface->device.Get(),queue.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,*frame);
    composite(surface->device.Get(),queue.Get(),DXGI_FORMAT_R10G10B10A2_UNORM,*frame);
    hud.setState(path,{{"active",true},{"show",false}});
    until([&]{return !state.frame.load();},"empty HUD clears submitted overlay");
    hud.setState(path,{{"active",true}});
    until([&]{return bool(state.frame.load());},"HUD returns after empty scene");
    const auto before=state.frame.load()->revision;
    hud.setState(path,{{"active",true},{"viewportWidth",64},{"viewportHeight",36}});
    until([&]{const auto next=state.frame.load();return next&&next->revision>before;},
          "republish when client and swapchain extents diverge");
    require(state.frame.load()->bounds.right>85&&state.frame.load()->bounds.right<110,
            "HUD scales with a larger provider swapchain without moving its relative position");
    hud.setState(path,{{"active",false}});
    require(!state.frame.load(),"disabled HUD is immediately clear");
    std::puts("PASS: preview HUD tiles are rendered without an on-screen window, SDR/HDR pixels match, and empty/disable clears output");
}
