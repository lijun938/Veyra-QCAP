// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/engine/PreviewHudPass.h"
#include "veyra/Log.h"

namespace veyra::engine {
namespace {
void transition(ID3D12GraphicsCommandList* list,ID3D12Resource* image,
                D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
    if(from==to)return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={image,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};
    list->ResourceBarrier(1,&b);
}
}
bool PreviewHudPass::prepare(ID3D12Device* device,DXGI_FORMAT format,unsigned slots) {
    if(pass_.pso)return format==format_&&holds_.size()==slots;
    if(failed_)return false;
    std::vector<uint8_t> vs,ps;
    if(!pipeline::loadShaderBytes("PreviewHud_vs.dxil",vs)||
       !pipeline::loadShaderBytes("PreviewHud_ps.dxil",ps)||
       !pass_.create(device,vs,ps,slots*4,format,1,false,2,true)) {
        pass_={};failed_=true;
        log::warn("preview-hud","cannot create GameSub GPU composite pass");
        return false;
    }
    holds_.resize(slots);
    format_=format;
    return true;
}
void PreviewHudPass::beginSlot(unsigned slot) {
    // A list cannot reuse its descriptors until CommandSlotRing acquired it.
    if(slot<holds_.size())holds_[slot]={};
    for(auto& h:holds_)if(h.fence&&h.fence->GetCompletedValue()>=h.value)h={};
}
void PreviewHudPass::submitted(unsigned slot,std::shared_ptr<const PreviewHud::Frame> frame,
                               ID3D12Fence* fence,uint64_t value) {
    if(frame&&slot<holds_.size())holds_[slot]={std::move(frame),fence,value};
}
void PreviewHudPass::close() {
    // The presentation owner drains the ring before releasing the pass.
    holds_.clear();pass_={};pqBackground_.Reset();failed_=false;
}
bool PreviewHudPass::draw(ID3D12Device* device,ID3D12GraphicsCommandList* list,ID3D12Resource* target,
                          D3D12_CPU_DESCRIPTOR_HANDLE rtv,const PreviewHud::Frame& frame,
                          unsigned slot,bool uiLayer) {
    if(!pass_.pso||slot>=holds_.size()||!frame.texture)return false;
    auto desc=target->GetDesc();
    if(desc.Width!=frame.surface->width||desc.Height!=frame.surface->height)return false;
    const RECT bound=frame.bounds;
    if(bound.right<=bound.left||bound.bottom<=bound.top)return false;
    const bool pq=format_==DXGI_FORMAT_R10G10B10A2_UNORM;
    const unsigned mode=pq?(uiLayer?3u:2u):format_==DXGI_FORMAT_R16G16B16A16_FLOAT?1u:0u;
    if(mode==2){
        if(!pqBackground_||pqBackground_->GetDesc().Width!=desc.Width||
           pqBackground_->GetDesc().Height!=desc.Height){
            // The caller drains the swapchain queue before changing its extent.
            D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_DEFAULT;
            desc.Flags=D3D12_RESOURCE_FLAG_NONE;
            if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
                D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(pqBackground_.ReleaseAndGetAddressOf()))))return false;
        }
        transition(list,target,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(list,pqBackground_.Get(),D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION src{target,D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION dst{pqBackground_.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_BOX region{UINT(bound.left),UINT(bound.top),0,UINT(bound.right),UINT(bound.bottom),1};
        list->CopyTextureRegion(&dst,region.left,region.top,0,&src,&region);
        transition(list,target,D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
        transition(list,pqBackground_.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    transition(list,frame.texture.Get(),frame.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    const auto idx=slot*4+(uiLayer?2:0);
    const auto cpu=pass_.heap->GetCPUDescriptorHandleForHeapStart().ptr+size_t(idx)*pass_.increment;
    pipeline::makeSrv(device,frame.texture.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,{cpu});
    pipeline::makeSrv(device,mode==2?pqBackground_.Get():nullptr,DXGI_FORMAT_R10G10B10A2_UNORM,{cpu+pass_.increment});
    ID3D12DescriptorHeap* heaps[]{pass_.heap.Get()};
    list->SetDescriptorHeaps(1,heaps);
    list->SetGraphicsRootSignature(pass_.rootSig.Get());
    list->SetPipelineState(pass_.pso.Get());
    list->SetGraphicsRoot32BitConstant(0,mode,0);
    list->SetGraphicsRootDescriptorTable(1,{pass_.heap->GetGPUDescriptorHandleForHeapStart().ptr+size_t(idx)*pass_.increment});
    const D3D12_VIEWPORT viewport{0,0,float(desc.Width),float(desc.Height),0,1};
    list->RSSetViewports(1,&viewport);list->RSSetScissorRects(1,&bound);
    list->OMSetRenderTargets(1,&rtv,FALSE,nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3,1,0,0);
    transition(list,frame.texture.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,frame.state);
    if(mode==2)transition(list,pqBackground_.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COMMON);
    return true;
}
}
