// SPDX-License-Identifier: Apache-2.0
#pragma once

// D3D11 has flat per-stage binding tables (b / t / s / u slots) and no register spaces, while the
// RHI's binding model - and the HLSL 5.1 files the D3D12 backend compiles - are (set, binding)
// addressed: `register(b0, space1)`. Slang may strip register spaces from generated HLSL, so this
// header also resolves unqualified registers when their original binding is unambiguous.
// It is pure and OS-independent so it is unit-tested everywhere (D3D11Tests):
//
//   * PlanBindings        walks a pipeline layout in (set, binding) order and hands every binding
//                         a flat slot in its D3D11 class (cbuffer / SRV / UAV / sampler), checking
//                         the D3D11 table limits.
//   * RemapHlslRegisters  rewrites `register(t0, space2)` into `register(t3)` in the HLSL text from
// that plan, so the SAME HLSL files serve D3D12 (spaces) and D3D11 (flat):
// no second copy of the shaders to keep in sync.
//
// Push constants follow the D3D12 convention (range i = `register(b<i>, space<sets.size()>)`) and
// get one reserved cbuffer slot per range after the layout's own cbuffers.

#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "RHI/Descriptors.hpp"
#include "RHI/d3d11/D3D11Convert.hpp"

namespace rhi::Dx11 {
    enum class SlotClass : uint8_t { Cbv, Srv, Uav, Sampler };

    struct PlannedBinding {
        uint32_t set = 0, binding = 0;
        BindingType type = BindingType::UniformBuffer;
        ShaderStage stages = ShaderStage::Vertex | ShaderStage::Fragment;
        SlotClass cls = SlotClass::Cbv;
        uint32_t slot = 0;          // the flat register index in `cls`
        uint32_t count = 1;         // consecutive slots (arrays of sampled textures)
        bool dynamicOffset = false;
        SamplerHandle staticSampler; // Sampler bindings baked into the layout (no BindGroup entry)
    };

    struct PlannedPush {
        ShaderStage stages = ShaderStage::Vertex | ShaderStage::Fragment;
        uint32_t offset = 0, size = 0;
        uint32_t slot = 0; // the cbuffer slot
    };

    struct BindingPlan {
        std::vector<PlannedBinding> bindings; // (set, binding) layout order
        std::vector<PlannedPush> push;
        uint32_t cbCount = 0, srvCount = 0, uavCount = 0, samplerCount = 0;
        uint32_t pushSpace = 0;               // the register space the push block declares (= sets.size())
        std::string error;                     // non-empty: the layout does not fit D3D11's tables

        const PlannedBinding* Find(uint32_t set, uint32_t binding) const {
            for (const PlannedBinding& b : bindings) if (b.set == set && b.binding == binding) return &b;
            return nullptr;
        }

        // The flat slot an HLSL `register(<cls><reg>, space<space>)` refers to.
        bool Lookup(SlotClass cls, uint32_t space, uint32_t reg, uint32_t& slotOut) const {
            if (cls == SlotClass::Cbv && space == pushSpace && reg < push.size()) { slotOut = push[reg].slot; return true; }
            for (const PlannedBinding& b : bindings) {
                if (b.cls != cls || b.set != space) continue;
                if (reg >= b.binding && reg < b.binding + b.count) { slotOut = b.slot + (reg - b.binding); return true; }
            }
            return false;
        }

        bool LookupUnqualified(SlotClass cls, uint32_t reg, uint32_t& slotOut) const {
            const PlannedBinding* match = nullptr;
            for (const PlannedBinding& b : bindings) {
                if (b.cls != cls || reg < b.binding || reg >= b.binding + b.count) continue;
                if (match) return false;
                match = &b;
            }
            if (!match) return false;
            slotOut = match->slot + (reg - match->binding);
            return true;
        }
    };

    struct SlotLimits {
        uint32_t cb = D3D11Abi::kMaxConstantBufferSlots;
        uint32_t srv = D3D11Abi::kMaxSrvSlots;
        uint32_t sampler = D3D11Abi::kMaxSamplerSlots;
        uint32_t uav = 8; // FL11_0 compute / pixel UAV slots (64 on 11.1 compute)
    };

    // `sets` are the bindings of each bind layout in set order. `compute`: a compute-visible storage
    // buffer is a writable UAV (u#) rather than a read-only SRV (t#), exactly as the D3D12 backend decides.
    inline BindingPlan PlanBindings(std::span<const std::span<const BindingDesc>> sets,
                                    std::span<const PipelineLayoutDesc::PushConstantRange> pushRanges,
                                    const SlotLimits& limits = {}) {
        BindingPlan plan;
        plan.pushSpace = static_cast<uint32_t>(sets.size());
        for (uint32_t set = 0; set < sets.size(); ++set) {
            for (const BindingDesc& b : sets[set]) {
                PlannedBinding p;
                p.set = set;
                p.binding = b.binding;
                p.type = b.type;
                p.stages = b.visibility == ShaderStage::None ? (ShaderStage::Vertex | ShaderStage::Fragment) : b.visibility;
                p.dynamicOffset = b.dynamicOffset;
                p.count = b.count ? b.count : 1;
                p.staticSampler = b.staticSampler;
                switch (b.type) {
                    case BindingType::UniformBuffer: p.cls = SlotClass::Cbv; p.count = 1; break;
                    case BindingType::StorageBuffer:
                        p.cls = Any(p.stages & ShaderStage::Compute) ? SlotClass::Uav : SlotClass::Srv;
                        p.count = 1;
                        break;
                    case BindingType::SampledTexture: p.cls = SlotClass::Srv; break;
                    case BindingType::StorageTexture: p.cls = SlotClass::Uav; p.count = 1; break;
                    case BindingType::Sampler: p.cls = SlotClass::Sampler; p.count = 1; break;
                }
                uint32_t* counter = p.cls == SlotClass::Cbv ? &plan.cbCount : p.cls == SlotClass::Srv ? &plan.srvCount
                                  : p.cls == SlotClass::Uav ? &plan.uavCount : &plan.samplerCount;
                p.slot = *counter;
                *counter += p.count;
                plan.bindings.push_back(p);
            }
        }
        for (const PipelineLayoutDesc::PushConstantRange& r : pushRanges) {
            PlannedPush push;
            push.stages = r.stages;
            push.offset = r.offset;
            push.size = r.size;
            push.slot = plan.cbCount++;
            plan.push.push_back(push);
        }
        if (plan.cbCount > limits.cb)
            plan.error = "needs " + std::to_string(plan.cbCount) + " constant-buffer slots (D3D11 has " + std::to_string(limits.cb) + ")";
        else if (plan.srvCount > limits.srv)
            plan.error = "needs " + std::to_string(plan.srvCount) + " shader-resource slots (D3D11 has " + std::to_string(limits.srv) + ")";
        else if (plan.samplerCount > limits.sampler)
            plan.error = "needs " + std::to_string(plan.samplerCount) + " sampler slots (D3D11 has " + std::to_string(limits.sampler) + ")";
        else if (plan.uavCount > limits.uav)
            plan.error = "needs " + std::to_string(plan.uavCount) + " unordered-access slots (this device has " + std::to_string(limits.uav) + ")";
        return plan;
    }

    struct HlslRemapResult {
        std::string text;
        uint32_t rewritten = 0;               // register(..., spaceN) clauses replaced
        std::vector<std::string> unmapped;    // clauses the plan had no binding for ("t2,space3"); they got spill slots
    };

    namespace detail {
        inline bool IsIdentChar(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
        inline bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    }

    // Rewrites every `register(<b|t|s|u><n>, space<m>)` outside comments / strings into the flat
    // `register(<class><slot>)` the plan assigns. A clause the plan does not know (a declared but
    // unused resource, a stale shader) gets a unique SPILL slot after the planned ones, so it can
    // never alias a real binding; it is reported in `unmapped`. `register(b0)` without a space is
    // left alone (a shader written for D3D11 or an internal one).
    inline HlslRemapResult RemapHlslRegisters(std::string_view src, const BindingPlan& plan) {
        using namespace detail;
        HlslRemapResult out;
        out.text.reserve(src.size());
        std::map<std::tuple<char, uint32_t, uint32_t>, uint32_t> spill;
        uint32_t nextSpill[4] = {plan.cbCount, plan.srvCount, plan.uavCount, plan.samplerCount};

        size_t i = 0;
        const size_t n = src.size();
        while (i < n) {
            const char c = src[i];
            if (c == '/' && i + 1 < n && src[i + 1] == '/') { // line comment
                const size_t end = src.find('\n', i);
                const size_t stop = end == std::string_view::npos ? n : end;
                out.text.append(src.substr(i, stop - i));
                i = stop;
                continue;
            }
            if (c == '/' && i + 1 < n && src[i + 1] == '*') { // block comment
                const size_t end = src.find("*/", i + 2);
                const size_t stop = end == std::string_view::npos ? n : end + 2;
                out.text.append(src.substr(i, stop - i));
                i = stop;
                continue;
            }
            if (c == '"') { // string literal (#include paths)
                size_t j = i + 1;
                while (j < n && src[j] != '"' && src[j] != '\n') ++j;
                if (j < n && src[j] == '"') ++j;
                out.text.append(src.substr(i, j - i));
                i = j;
                continue;
            }
            const bool atWord = src.compare(i, 8, "register") == 0 && (i == 0 || !IsIdentChar(src[i - 1]))
                                && (i + 8 >= n || !IsIdentChar(src[i + 8]));
            if (!atWord) { out.text.push_back(c); ++i; continue; }

            // Parse: register ( <class><digits> [ , space<digits> ] )
            size_t j = i + 8;
            auto skip = [&] { while (j < n && IsSpace(src[j])) ++j; };
            skip();
            bool ok = j < n && src[j] == '(';
            char cls = 0;
            uint32_t reg = 0, space = 0;
            bool hasSpace = false;
            bool hasComma = false;
            if (ok) {
                ++j; skip();
                ok = j < n && (src[j] == 'b' || src[j] == 't' || src[j] == 's' || src[j] == 'u' ||
                               src[j] == 'B' || src[j] == 'T' || src[j] == 'S' || src[j] == 'U');
                if (ok) {
                    cls = static_cast<char>(src[j] | 0x20);
                    ++j;
                    const size_t digits = j;
                    while (j < n && src[j] >= '0' && src[j] <= '9') { reg = reg * 10 + static_cast<uint32_t>(src[j] - '0'); ++j; }
                    ok = j > digits;
                }
            }
            if (ok) {
                skip();
                if (j < n && src[j] == ',') {
                    hasComma = true;
                    ++j; skip();
                    if (src.compare(j, 5, "space") == 0) {
                        j += 5;
                        const size_t digits = j;
                        while (j < n && src[j] >= '0' && src[j] <= '9') { space = space * 10 + static_cast<uint32_t>(src[j] - '0'); ++j; }
                        hasSpace = j > digits;
                        skip();
                    }
                }
                ok = j < n && src[j] == ')' && (hasSpace || !hasComma);
            }
            if (!ok) {
                out.text.append("register");
                i += 8;
                continue;
            }
            ++j; // past ')'
            const SlotClass slotClass = cls == 'b' ? SlotClass::Cbv : cls == 't' ? SlotClass::Srv : cls == 'u' ? SlotClass::Uav : SlotClass::Sampler;
            uint32_t slot = 0;
            if (!hasSpace) {
                if (!plan.LookupUnqualified(slotClass, reg, slot)) {
                    out.unmapped.push_back(std::string(1, cls) + std::to_string(reg) + " (register space unavailable or ambiguous)");
                    out.text.append(src.substr(i, j - i));
                } else if (slot == reg) {
                    out.text.append(src.substr(i, j - i));
                } else {
                    out.text += "register(";
                    out.text.push_back(cls);
                    out.text += std::to_string(slot);
                    out.text.push_back(')');
                    ++out.rewritten;
                }
                i = j;
                continue;
            }
            if (!plan.Lookup(slotClass, space, reg, slot)) {
                const auto key = std::make_tuple(cls, space, reg);
                auto it = spill.find(key);
                if (it == spill.end()) {
                    it = spill.emplace(key, nextSpill[static_cast<size_t>(slotClass)]++).first;
                    out.unmapped.push_back(std::string(1, cls) + std::to_string(reg) + ",space" + std::to_string(space));
                }
                slot = it->second;
            }
            out.text += "register(";
            out.text.push_back(cls);
            out.text += std::to_string(slot);
            out.text.push_back(')');
            ++out.rewritten;
            i = j;
        }
        return out;
    }
}
