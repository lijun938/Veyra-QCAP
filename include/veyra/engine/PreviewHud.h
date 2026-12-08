// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <d3d12.h>
#include <wrl/client.h>

namespace veyra::engine {

// The UI renders only transparent HUD pixels and publishes immutable textures.
// The presenter never waits for Qt; the last finished texture remains visible
// until its replacement is ready.
struct PreviewHud {
    struct Surface {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        unsigned width=0,height=0;
    };
    struct Frame {
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        std::shared_ptr<const Surface> surface;
        D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COMMON;
        RECT bounds{};
        uint64_t revision=0;
    };
    std::atomic_bool enabled{false};
    std::atomic<uint64_t> revision{0};
    std::atomic<std::shared_ptr<const Surface>> surface;
    std::atomic<std::shared_ptr<const Frame>> frame;
};
}
