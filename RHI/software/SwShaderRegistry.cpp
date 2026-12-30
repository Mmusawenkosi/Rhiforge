// SPDX-License-Identifier: Apache-2.0
#include <map>
#include <mutex>

#include "RHI/software/SoftwareShader.hpp"

namespace rhi::Software {
    namespace {
        struct Registry {
            std::mutex mutex;
            std::map<std::string, VertexProgram> vertex;
            std::map<std::string, FragmentProgram> fragment;
            std::map<std::string, ComputeProgram> compute;
        };
        Registry& Reg() {
            static Registry r;
            return r;
        }
        template <typename T>
        std::optional<T> Find(const std::map<std::string, T>& m, const std::string& name) {
            const auto it = m.find(name);
            if (it == m.end()) return std::nullopt;
            return it->second;
        }
    }

    void RegisterProgram(const std::string& name, VertexProgram p) { std::lock_guard<std::mutex> l(Reg().mutex); Reg().vertex[name] = std::move(p); }
    void RegisterProgram(const std::string& name, FragmentProgram p) { std::lock_guard<std::mutex> l(Reg().mutex); Reg().fragment[name] = std::move(p); }
    void RegisterProgram(const std::string& name, ComputeProgram p) { std::lock_guard<std::mutex> l(Reg().mutex); Reg().compute[name] = std::move(p); }

    std::optional<VertexProgram> FindVertexProgram(const std::string& name) { std::lock_guard<std::mutex> l(Reg().mutex); return Find(Reg().vertex, name); }
    std::optional<FragmentProgram> FindFragmentProgram(const std::string& name) { std::lock_guard<std::mutex> l(Reg().mutex); return Find(Reg().fragment, name); }
    std::optional<ComputeProgram> FindComputeProgram(const std::string& name) { std::lock_guard<std::mutex> l(Reg().mutex); return Find(Reg().compute, name); }
}
