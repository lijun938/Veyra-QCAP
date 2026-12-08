// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "veyra/engine/PreviewHud.h"
#include "veyra/pipeline/GpuPassUtils.h"

namespace veyra::engine {

class PreviewHudPass {
public:
    bool prepare(ID3D12Device*,DXGI_FORMAT,unsigned slots);
    bool draw(ID3D12Device*,ID3D12GraphicsCommandList*,ID3D12Resource* target,
              D3D12_CPU_DESCRIPTOR_HANDLE rtv,const PreviewHud::Frame&,unsigned slot,bool uiLayer);
    void beginSlot(unsigned slot);
    void submitted(unsigned slot,std::shared_ptr<const PreviewHud::Frame>,ID3D12Fence*,uint64_t);
    void close();
private:
    struct Hold {
        std::shared_ptr<const PreviewHud::Frame> frame;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        uint64_t value=0;
    };
    std::vector<Hold> holds_;
    pipeline::GraphicsPass pass_;
    Microsoft::WRL::ComPtr<ID3D12Resource> pqBackground_;
    DXGI_FORMAT format_=DXGI_FORMAT_UNKNOWN;
    bool failed_=false;
};
}
