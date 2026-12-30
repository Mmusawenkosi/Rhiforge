// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgl1/GL1Reflect.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace rhi::Gl1 {
    namespace {
        std::string Trim(const std::string& s) {
            size_t b = 0, e = s.size();
            while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            return s.substr(b, e - b);
        }

        std::string StripLineComment(const std::string& s) {
            const size_t at = s.find("//");
            return at == std::string::npos ? s : s.substr(0, at);
        }

        // Splits on whitespace and the punctuation a declaration uses; keeps '[' ']' as their own tokens.
        std::vector<std::string> Tokens(const std::string& s) {
            std::vector<std::string> out;
            std::string cur;
            const auto flush = [&] { if (!cur.empty()) { out.push_back(cur); cur.clear(); } };
            for (char c : s) {
                if (std::isspace(static_cast<unsigned char>(c)) || c == ';' || c == ',') flush();
                else if (c == '[' || c == ']') { flush(); out.emplace_back(1, c); }
                else cur.push_back(c);
            }
            flush();
            return out;
        }

        bool IsPrecision(const std::string& t) { return t == "lowp" || t == "mediump" || t == "highp"; }

        uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

        // `uniform [precision] type name[ [N] ];` -> member (kind Unsupported on a type std140 cannot place)
        bool ParseMember(const std::string& line, UniformMember& out, std::string* samplerName) {
            const std::vector<std::string> t = Tokens(line);
            size_t i = 0;
            if (i >= t.size() || t[i] != "uniform") return false;
            ++i;
            if (i < t.size() && IsPrecision(t[i])) ++i;
            if (i + 1 >= t.size()) return false;
            const std::string& type = t[i];
            const std::string& name = t[i + 1];
            if (type == "sampler2D" || type == "samplerCube") {
                if (samplerName) *samplerName = name;
                return false;
            }
            out.name = name;
            out.kind = ParseUniformKind(type.c_str(), type.size());
            out.arrayCount = 1;
            out.isArray = false;
            if (i + 4 < t.size() && t[i + 2] == "[" && t[i + 4] == "]") {
                out.isArray = true;
                out.arrayCount = static_cast<uint32_t>(std::max(1, std::atoi(t[i + 3].c_str())));
            }
            return true;
        }
    }

    uint32_t Std140Place(uint32_t& offset, UniformKind kind, bool isArray, uint32_t arrayCount) {
        const UniformLayoutInfo info = Std140Info(kind);
        if (info.size == 0) return offset;
        const uint32_t align = isArray ? 16u : info.alignment;
        offset = AlignUp(offset, align);
        const uint32_t start = offset;
        offset += isArray ? info.stride * arrayCount : info.size;
        return start;
    }

    ShaderReflection ReflectGlsl1(const std::vector<std::string>& sources) {
        ShaderReflection r;
        const auto addSampler = [&](const std::string& n) {
            if (std::find(r.samplers.begin(), r.samplers.end(), n) == r.samplers.end()) r.samplers.push_back(n);
        };
        const auto addAttrib = [&](const AttribDecl& a) {
            for (AttribDecl& e : r.attribs) {
                if (e.name == a.name) { if (e.location < 0) e.location = a.location; return; }
            }
            r.attribs.push_back(a);
        };

        for (const std::string& source : sources) {
            std::istringstream in(source);
            std::string raw;
            UniformBlock cur;
            bool inBlock = false;
            uint32_t offset = 0;
            while (std::getline(in, raw)) {
                const std::string line = Trim(raw);
                if (line.rfind("//@ubo", 0) == 0) {
                    const std::vector<std::string> t = Tokens(line.substr(6));
                    if (t.empty()) { r.error = "//@ubo needs a block name"; return r; }
                    cur = UniformBlock{};
                    cur.name = t[0];
                    cur.isPush = cur.name == "TitanPush";
                    inBlock = true;
                    offset = 0;
                    continue;
                }
                if (line.rfind("//@endubo", 0) == 0) {
                    if (!inBlock) { r.error = "//@endubo without //@ubo"; return r; }
                    cur.size = AlignUp(offset, 16);
                    // Merge into an earlier declaration of the same block (vertex + fragment both declare it).
                    UniformBlock* existing = nullptr;
                    for (UniformBlock& b : r.blocks) if (b.name == cur.name) existing = &b;
                    if (!existing) {
                        r.blocks.push_back(cur);
                    } else {
                        for (const UniformMember& m : cur.members) {
                            const bool known = std::any_of(existing->members.begin(), existing->members.end(),
                                                           [&](const UniformMember& e) { return e.name == m.name; });
                            if (!known) existing->members.push_back(m);
                        }
                        existing->size = std::max(existing->size, cur.size);
                    }
                    inBlock = false;
                    continue;
                }
                if (inBlock && line.rfind("//@skip", 0) == 0) {
                    offset += static_cast<uint32_t>(std::max(0, std::atoi(line.c_str() + 7)));
                    continue;
                }
                const std::string code = Trim(StripLineComment(line));
                if (code.empty()) continue;

                if (code.rfind("uniform", 0) == 0) {
                    UniformMember m;
                    std::string samplerName;
                    if (ParseMember(code, m, &samplerName)) {
                        if (!inBlock) continue; // a plain loose uniform: not part of the RHI binding model
                        if (m.kind == UniformKind::Unsupported) {
                            r.error = "unsupported uniform type in block '" + cur.name + "' for member '" + m.name + "'";
                            return r;
                        }
                        m.offset = Std140Place(offset, m.kind, m.isArray, m.arrayCount);
                        cur.members.push_back(m);
                    } else if (!samplerName.empty()) {
                        addSampler(samplerName);
                    }
                    continue;
                }
                if (code.rfind("attribute", 0) == 0) {
                    const std::vector<std::string> t = Tokens(code);
                    size_t i = 1;
                    if (i < t.size() && IsPrecision(t[i])) ++i;
                    if (i + 1 >= t.size()) continue;
                    AttribDecl a;
                    a.name = t[i + 1];
                    a.isVertexId = a.name == kVertexIdAttribName;
                    const size_t loc = line.find("//@loc");
                    if (loc != std::string::npos) a.location = std::atoi(line.c_str() + loc + 6);
                    addAttrib(a);
                }
            }
            if (inBlock) { r.error = "//@ubo '" + cur.name + "' is not closed by //@endubo"; return r; }
        }
        return r;
    }
}
