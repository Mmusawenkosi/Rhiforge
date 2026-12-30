// SPDX-License-Identifier: Apache-2.0
// Phase 4: the D3D12 device's memory-budget query (the F1 / residency data through
// IDXGIAdapter3::QueryVideoMemoryInfo). Windows-only. GetGpuInfo itself lives in
// D3D12Device.cpp (built at construction); this file carries the budget plumbing.

#include "RHI/d3d12/D3D12Shared.hpp"

#include <dxgi1_6.h>

#include "RHI/d3d12/D3D12Device.hpp"

namespace rhi::Dx12 {
    // IDevice::GetMemoryBudget: the adapter's dedicated budget + usage (0 when the driver
    // reports nothing — the residency planner treats that as "no budget data").
    IDevice::MemoryBudget D3D12Device::GetMemoryBudget() const {
        if (!m_impl->adapter) return {};
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(m_impl->adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
            return {};
        MemoryBudget budget;
        budget.usedBytes = info.CurrentUsage;
        budget.budgetBytes = info.Budget;
        return budget;
    }
}
