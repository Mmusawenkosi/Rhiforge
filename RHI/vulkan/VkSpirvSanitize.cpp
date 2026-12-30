// SPDX-License-Identifier: Apache-2.0
#include "RHI/vulkan/VkSpirvSanitize.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace rhi::Vk {
    namespace {
        constexpr uint32_t kSpirvMagic = 0x07230203;
        constexpr uint16_t kOpEntryPoint = 15;
        constexpr uint16_t kOpDecorate = 71;
        constexpr uint16_t kOpMemberDecorate = 72;
        constexpr uint16_t kOpFunction = 54;
        constexpr uint16_t kOpFunctionEnd = 56;
        constexpr uint16_t kOpFunctionCall = 57;
        constexpr uint16_t kOpVariable = 59;
        constexpr uint16_t kOpTypePointer = 32;
        constexpr uint16_t kOpTypeVector = 23;
        constexpr uint16_t kOpTypeStruct = 30;
        constexpr uint32_t kDecoLocation = 30;
        constexpr uint32_t kDecoBuiltIn = 11;
        constexpr uint32_t kStorageInput = 1;   // SPIR-V storage classes: 0=UniformConstant,
        constexpr uint32_t kStorageOutput = 3;  // 1=Input, 2=Uniform, 3=Output, 7=Function
        constexpr uint32_t kModelVertex = 0;
        constexpr uint32_t kModelFragment = 4;

        // One OpEntryPoint: [opcode] [model] [entry id] [name literal...] [interface ids...]
        struct EntryPointRef {
            size_t opcodeIndex = 0;    // word index of the word-count/opcode word
            uint32_t model = 0;
            uint32_t entry = 0;
            size_t nameWords = 0;      // literal name words, opcode word not included
            size_t interfaceWords = 0; // words currently listed as the interface
        };

        struct FunctionBody {
            std::vector<uint32_t> calls;
            std::unordered_set<uint32_t> usedVars;
        };

        // Length of the NUL-terminated, NUL-padded literal name at operand word 2.
        size_t LiteralNameWords(const uint32_t* operands, size_t operandCount) {
            if (operandCount < 3) return 0;
            const char* raw = reinterpret_cast<const char*>(operands + 2);
            const size_t span = (operandCount - 2) * 4;
            size_t len = 0;
            while (len < span && raw[len] != '\0') ++len;
            if (len == span) return span / 4; // malformed (no terminator): keep the span intact
            return (len + 1 + 3) / 4;
        }

        // Everything the repairs need from one parse pass. Module-scope OpVariables appear
        // outside function bodies in the stream; inside a body only their USE (as any operand)
        // matters. Ids are unique per module, so a type id can never alias a variable id and the
        // operand scan can match variables without knowing each opcode's operand layout.
        struct ParsedModule {
            std::unordered_map<uint32_t, uint32_t> moduleVars;     // var id -> storage class
            std::unordered_map<uint32_t, uint32_t> locations;      // id -> Location decoration
            std::unordered_map<uint32_t, uint32_t> builtins;       // id -> BuiltIn decoration
            std::unordered_map<uint32_t, uint32_t> pointeeType;    // pointer type id -> pointee
            std::unordered_map<uint32_t, uint32_t> varPointerType; // var id -> its OpTypePointer id
            std::unordered_map<uint32_t, FunctionBody> functions;  // function id -> body
            std::vector<EntryPointRef> entries;
            // Struct-aware linkage (slangc / glslang emit interface structs whose members, not
            // the variable itself, carry the locations): struct type id -> member type ids, and
            // (type, member) -> Location. OpTypeStruct is opcode 30, OpMemberDecorate is 72.
            std::unordered_map<uint32_t, std::vector<uint32_t>> structMembers;
            std::unordered_map<uint64_t, uint32_t> memberLocations; // (typeId<<32|member) -> loc
            std::unordered_map<uint64_t, uint32_t> memberBuiltins;  // (typeId<<32|member) -> builtin
            // Vector type id -> component count (OpTypeVector, opcode 23) for signatures /
            // footprints. Scalars and everything else are "one location" wide.
            std::unordered_map<uint32_t, uint32_t> vectorComponents;
            bool malformed = false;
        };

        // Whether operand word `k` of an in-function instruction can name a MODULE-SCOPE VARIABLE.
        // A variable is only ever reached through a pointer operand, so this is a whitelist of the
        // pointer-taking opcodes. The earlier blacklist (WordIsLiteral) kept missing literal-bearing
        // opcodes (OpCompositeExtract, OpVectorShuffle, memory-access masks, OpSwitch...) whose
        // literal values collide with variable ids and dragged the vertex Outputs into the
        // fragment interface.
        bool WordMayBePointer(uint16_t opcode, size_t k) {
            switch (opcode) {
                case 61:  return k == 2;            // OpLoad  [rt, res, POINTER, ...]
                case 62:  return k == 0;            // OpStore [POINTER, object, ...]
                case 63:  return k <= 1;            // OpCopyMemory [target, source]
                case 64:  return k <= 1;            // OpCopyMemorySized
                case 65: case 66: case 67: case 68: // Access chains / ptr access chains
                case 69:  return k == 2;            // OpArrayLength / chains: base pointer
                case 60:  return k == 2;            // OpImageTexelPointer
                case 57:  return k >= 3;            // OpFunctionCall args (pointer arguments)
                case 12:  return k >= 4;            // OpExtInst args (modf/frexp take pointers)
                case 227: case 228: case 229: case 230: case 231: case 232: case 233: case 234:
                case 235: case 236: case 237: case 238: case 239: case 240: case 241: case 242:
                    return k == 2;                  // OpAtomic*  [rt, res, POINTER, ...]
                default:  return false;
            }
        }

        ParsedModule Parse(const std::vector<uint32_t>& spirv) {
            ParsedModule m;
            uint32_t current = 0;
            bool inFunction = false;
            for (size_t i = 5; i < spirv.size() && !m.malformed;) {
                const uint32_t count = spirv[i] >> 16;
                const uint32_t opcode = spirv[i] & 0xFFFF;
                if (count == 0 || i + count > spirv.size()) {
                    m.malformed = true;
                    break;
                }
                const uint32_t* w = spirv.data() + i + 1;
                const size_t operands = count - 1;
                if (opcode == kOpEntryPoint) {
                    if (operands < 3) { m.malformed = true; break; }
                    EntryPointRef ref;
                    ref.opcodeIndex = i;
                    ref.model = w[0];
                    ref.entry = w[1];
                    ref.nameWords = LiteralNameWords(w, operands);
                    if (ref.nameWords > operands - 2) { m.malformed = true; break; }
                    ref.interfaceWords = operands - 2 - ref.nameWords;
                    m.entries.push_back(ref);
                } else if (opcode == kOpFunction && operands >= 2) {
                    current = w[1];
                    inFunction = true;
                    m.functions[current];
                } else if (opcode == kOpFunctionEnd) {
                    inFunction = false;
                } else if (!inFunction && opcode == kOpVariable && operands >= 3) {
                    // OpVariable layout in these blobs: [result type, result id, storage class]
                    // (verified against OpName targets: aPos id 6 sc 1, TexCoord id 7 sc 3,
                    // baseColor id 12 sc 0). Module scope here = outside function bodies.
                    m.moduleVars[w[1]] = w[2];
                    m.varPointerType[w[1]] = w[0];
                } else if (!inFunction && opcode == kOpTypePointer && operands >= 3) {
                    m.pointeeType[w[0]] = w[2];
                } else if (!inFunction && opcode == kOpTypeVector && operands >= 3) {
                    m.vectorComponents[w[0]] = w[2];
                } else if (!inFunction && opcode == kOpTypeStruct && operands >= 1) {
                    m.structMembers[w[0]].assign(w + 1, w + operands);
                } else if (!inFunction && opcode == kOpDecorate && operands >= 3) {
                    if (w[1] == kDecoLocation) m.locations[w[0]] = w[2];
                    if (w[1] == kDecoBuiltIn) m.builtins[w[0]] = w[2];
                } else if (!inFunction && opcode == kOpMemberDecorate && operands >= 4) {
                    if (w[2] == kDecoLocation)
                        m.memberLocations[(static_cast<uint64_t>(w[0]) << 32) | w[1]] = w[3];
                    if (w[2] == kDecoBuiltIn)
                        m.memberBuiltins[(static_cast<uint64_t>(w[0]) << 32) | w[1]] = w[3];
                } else if (inFunction && current != 0) {
                    FunctionBody& body = m.functions[current];
                    // Operands that name a module-scope variable mark it referenced. Ids are
                    // unique, so a type id can never alias a variable id - but a LITERAL can
                    // (WordIsLiteral above: the OpExtInst instruction number vs the vertex
                    // varying id). Function-local variables are not in moduleVars either.
                    for (size_t k = 0; k < operands; ++k) {
                        if (!WordMayBePointer(opcode, k)) continue;
                        if (m.moduleVars.count(w[k])) body.usedVars.insert(w[k]);
                    }
                    // OpFunctionCall: [return type, target function, args...] — track the target
                    // so the call graph is walked from each entry point.
                    if (opcode == kOpFunctionCall && operands >= 2) body.calls.push_back(w[1]);
                }
                i += count;
            }
            return m;
        }

        // Module-scope variables reachable from one entry function: its own references plus
        // everything its call graph references (cycle-safe; helpers can be mutually recursive).
        std::unordered_set<uint32_t> ReferencedFrom(const ParsedModule& m, uint32_t entryFunction) {
            std::unordered_set<uint32_t> vars;
            std::unordered_set<uint32_t> visited;
            std::vector<uint32_t> stack{entryFunction};
            while (!stack.empty()) {
                const uint32_t f = stack.back();
                stack.pop_back();
                if (!visited.insert(f).second) continue;
                auto it = m.functions.find(f);
                if (it == m.functions.end()) continue;
                vars.insert(it->second.usedVars.begin(), it->second.usedVars.end());
                for (uint32_t target : it->second.calls) {
                    if (!visited.count(target)) stack.push_back(target);
                }
            }
            return vars;
        }

        // A type's location footprint: how many consecutive locations its value consumes.
        // Vectors consume ceil(components / 4); structs consume the sum over their members.
        // Scalars and anything unknown consume 1 (the conservative default).
        uint32_t LocationFootprint(const ParsedModule& m, uint32_t typeId) {
            uint32_t total = 0;
            if (auto st = m.structMembers.find(typeId); st != m.structMembers.end()) {
                for (uint32_t member : st->second) total += LocationFootprint(m, member);
                return total ? total : 1;
            }
            if (auto v = m.vectorComponents.find(typeId); v != m.vectorComponents.end())
                return (v->second + 3) / 4;
            return 1; // scalar or opaque: one location
        }

        // Canonical signature of an interface type: matches an FS Input struct against a VS Output
        // struct WITHOUT comparing type ids (compilers emit separate struct types per storage
        // class). Vectors are "vN" (component count), scalars/opaques are "s". Two types with the
        // same member layout produce the same string.
        void TypeSignature(const ParsedModule& m, uint32_t typeId, std::string& out) {
            if (auto st = m.structMembers.find(typeId); st != m.structMembers.end()) {
                out += "struct(";
                for (uint32_t member : st->second) TypeSignature(m, member, out);
                out += ')';
                return;
            }
            if (auto v = m.vectorComponents.find(typeId); v != m.vectorComponents.end()) {
                out += 'v';
                out += std::to_string(v->second);
                return;
            }
            out += 's'; // scalar or unrecognised: same width class
        }
    } // namespace

    bool CompleteSpirvEntryInterfaces(std::vector<uint32_t>& spirv) {
        if (spirv.size() < 5 || spirv[0] != kSpirvMagic) return false;

        const ParsedModule m = Parse(spirv);
        if (m.malformed) return false; // let CreateShaderModule reject it with its own message

        bool modified = false;

        // Referenced sets are shared by both repairs; compute each entry's set once.
        std::unordered_map<uint32_t, std::unordered_set<uint32_t>> referencedCache;
        auto Referenced = [&](const EntryPointRef& ref) -> const std::unordered_set<uint32_t>& {
            auto it = referencedCache.find(ref.entry);
            if (it == referencedCache.end())
                it = referencedCache.emplace(ref.entry, ReferencedFrom(m, ref.entry)).first;
            return it->second;
        };

        // ── Repair 1: interface := exactly the referenced set ────────────────────────────────
        // SPIR-V 1.4+ (what Vulkan 1.3 validates against) requires EVERY module-scope variable an
        // entry point references to be listed — Input, Output, Uniform, UniformConstant, all of
        // them (older slangc omits the textures/samplers). Adds missing referenced vars of any
        // storage class and drops cross-listed unreferenced ones: those put two Input variables
        // on one location and made the pipeline linker demand the other stage's varyings.
        std::unordered_map<size_t, std::vector<uint32_t>> newInterfaces;
        for (const EntryPointRef& ref : m.entries) {
            const uint32_t* w = spirv.data() + ref.opcodeIndex + 1;
            std::vector<uint32_t> replacement;
            std::unordered_set<uint32_t> emitted;
            for (size_t k = 0; k < ref.interfaceWords; ++k) {
                const uint32_t id = w[2 + ref.nameWords + k];
                if (!emitted.insert(id).second) continue; // duplicate listing: drop it
                // Keep ids that are not module-scope variables (not ours to judge). Drop
                // module-scope ones this entry's call graph does not reference — EXCEPT located
                // Output variables: a listed, located Output nothing reads is exactly what
                // Repair 3 fabricated (compilers never emit that shape), so it must survive.
                // The exemption is VERTEX-only: a fragment entry that lists an unreferenced Output
                // is a vertex varying that leaked in (an old literal-aliasing bug baked into the
                // committed blobs) - it makes validation report "fragMain writes Output location N
                // but there is no pColorAttachments[N]" and breaks the stage linkage.
                if (!m.moduleVars.count(id) || Referenced(ref).count(id) ||
                    (ref.model == kModelVertex && m.moduleVars.at(id) == kStorageOutput && m.locations.count(id))) {
                    replacement.push_back(id);
                }
            }
            const size_t kept = replacement.size();
            for (uint32_t var : Referenced(ref)) {
                if (m.moduleVars.count(var) && !emitted.count(var)) replacement.push_back(var);
            }
            std::sort(replacement.begin() + kept, replacement.end()); // deterministic append order
            const std::vector<uint32_t> current(w + 2 + ref.nameWords,
                                                w + 2 + ref.nameWords + ref.interfaceWords);
            if (replacement != current) {
                modified = true;
                newInterfaces.emplace(ref.opcodeIndex, std::move(replacement));
            }
        }

        // ── Repair 2: vertex-output Locations aligned to the fragment inputs ─────────────────
        // The stage-linkage check matches FS Inputs against VS Outputs BY LOCATION. Two compiler
        // shapes leave a vertex output without a usable location:
        //   - an individual Output variable with no (or a mismatched) OpDecorate Location, and
        //   - an interface STRUCT (block) whose members carry no OpMemberDecorate Locations,
        //     which is what the user's slangc emitted: the fragment stage declared the varying as
        //     an individual "Input at location 1" while the vertex stage's varying lived inside an
        //     undecorated struct — the linker found "no Output declared there".
        // For each FS input location the vertex stage does not cover, the matching producer is
        // located by canonical type signature (member-wise for structs): a unique same-shape
        // candidate gets the FS location as an OpDecorate (variable) or OpMemberDecorate (struct
        // member). Ambiguity is left alone rather than guessed.
        const EntryPointRef* vert = nullptr;
        const EntryPointRef* frag = nullptr;
        for (const EntryPointRef& ref : m.entries) {
            if (ref.model == kModelVertex && !vert) vert = &ref;
            if (ref.model == kModelFragment && !frag) frag = &ref;
        }
        struct LocationAssign {
            uint32_t id = 0;      // variable id, or the STRUCT TYPE id for a member assignment
            uint32_t member = 0;  // member index (member assignments only)
            bool isMember = false;
            uint32_t loc = 0;
        };
        std::vector<LocationAssign> assigns;
        struct Fabricated { uint32_t loc = 0; uint32_t pointee = 0; };
        std::vector<Fabricated> fabricated;
        if (vert && frag) {
            const auto& fsRefs = Referenced(*frag);
            const auto& vsRefs = Referenced(*vert);
            std::unordered_set<uint32_t> vsConsidered = vsRefs;
            {   // Interface-listed outputs count even when nothing reads them (Repair 3's
                // fabricated outputs are exactly that): without this the next pass would
                // fabricate the same location again.
                const uint32_t* vertW = spirv.data() + vert->opcodeIndex + 1;
                const size_t nw = LiteralNameWords(vertW, (spirv[vert->opcodeIndex] >> 16) - 1);
                for (size_t k = 0; k < vert->interfaceWords; ++k)
                    vsConsidered.insert(vertW[2 + nw + k]);
            }

            // What each stage side declares. A variable is either located ITSELF (OpDecorate
            // Location) or via its struct type's member Locations (OpMemberDecorate); members
            // without any location are the repair candidates. fsAnchors: FS input locations ->
            // the canonical signature a vertex producer there must have. vsCovered: locations
            // the vertex stage already produces. vsVars: individual (non-struct) output vars by
            // signature; vsMembers: struct output members by signature.
            struct Anchor { std::string sig; uint32_t pointee = 0; }; // pointee: to fabricate a missing output (Repair 3)
            std::unordered_map<uint32_t, Anchor> fsAnchors;
            std::unordered_set<uint32_t> vsCovered;
            struct Candidate { uint32_t var; uint32_t type; int32_t member; std::string sig; };
            std::vector<Candidate> vsCandidates; // member = -1 for a whole-variable candidate
            auto Signature = [&](uint32_t type) {
                std::string s;
                TypeSignature(m, type, s);
                return s;
            };
            auto Pointee = [&](uint32_t v, uint32_t& type) {
                auto ptr = m.varPointerType.find(v);
                if (ptr == m.varPointerType.end()) return false;
                auto pt = m.pointeeType.find(ptr->second);
                if (pt == m.pointeeType.end()) return false;
                type = pt->second;
                return true;
            };

            for (uint32_t v : fsRefs) {
                auto sc = m.moduleVars.find(v);
                if (sc == m.moduleVars.end() || sc->second != kStorageInput) continue;
                if (m.builtins.count(v)) continue;
                uint32_t type = 0;
                if (!Pointee(v, type)) continue;
                auto varLoc = m.locations.find(v);
                if (varLoc != m.locations.end()) {
                    auto st = m.structMembers.find(type);
                    if (st != m.structMembers.end()) {
                        // A struct input located at its variable: the members consume the
                        // following locations in declaration order, each with its own shape.
                        uint32_t at = varLoc->second;
                        for (uint32_t memberType : st->second) {
                            const uint32_t width = LocationFootprint(m, memberType);
                            for (uint32_t k = 0; k < width; ++k) fsAnchors[at + k] = {Signature(memberType), memberType};
                            at += width;
                        }
                        continue;
                    }
                    const uint32_t width = LocationFootprint(m, type);
                    for (uint32_t k = 0; k < width; ++k) fsAnchors[varLoc->second + k] = {Signature(type), type};
                    continue;
                }
                auto st = m.structMembers.find(type);
                if (st == m.structMembers.end()) continue;
                for (size_t i = 0; i < st->second.size(); ++i) {
                    auto ml = m.memberLocations.find((static_cast<uint64_t>(type) << 32) | i);
                    if (ml == m.memberLocations.end()) continue;
                    const uint32_t width = LocationFootprint(m, st->second[i]);
                    for (uint32_t k = 0; k < width; ++k) fsAnchors[ml->second + k] = {Signature(st->second[i]), st->second[i]};
                }
            }
            for (uint32_t v : vsConsidered) {
                auto sc = m.moduleVars.find(v);
                if (sc == m.moduleVars.end() || sc->second != kStorageOutput) continue;
                if (m.builtins.count(v)) continue; // gl_Position and friends
                uint32_t type = 0;
                if (!Pointee(v, type)) continue;
                auto varLoc = m.locations.find(v);
                if (varLoc != m.locations.end()) {
                    const uint32_t width = LocationFootprint(m, type);
                    for (uint32_t k = 0; k < width; ++k) vsCovered.insert(varLoc->second + k);
                    vsCandidates.push_back({v, type, -1, Signature(type)}); // individual output
                    continue;
                }
                auto st = m.structMembers.find(type);
                if (st == m.structMembers.end()) {
                    // individual output with NO Location yet: the candidate Repair 2 exists for
                    vsCandidates.push_back({v, type, -1, Signature(type)});
                    continue;
                }
                for (size_t i = 0; i < st->second.size(); ++i) {
                    const uint64_t key = (static_cast<uint64_t>(type) << 32) | i;
                    if (m.memberBuiltins.count(key)) continue;
                    auto ml = m.memberLocations.find(key);
                    if (ml != m.memberLocations.end()) {
                        const uint32_t width = LocationFootprint(m, st->second[i]);
                        for (uint32_t k = 0; k < width; ++k) vsCovered.insert(ml->second + k);
                        continue;
                    }
                    vsCandidates.push_back({v, type, static_cast<int32_t>(i), Signature(st->second[i])});
                }
            }

            std::vector<uint32_t> uncovered;
            for (const auto& [loc, anchor] : fsAnchors) {
                (void)anchor;
                if (!vsCovered.count(loc)) uncovered.push_back(loc);
            }
            std::sort(uncovered.begin(), uncovered.end()); // ascending: struct footprints stay sane
            struct Ambiguous { uint32_t loc = 0; std::string sig; uint32_t pointee = 0; };
            std::vector<Ambiguous> ambiguous;
            for (uint32_t loc : uncovered) {
                const Anchor& wanted = fsAnchors[loc];
                const Candidate* match = nullptr;
                size_t matches = 0;
                for (const Candidate& c : vsCandidates) {
                    if (c.sig != wanted.sig) continue;
                    if (c.member < 0) {
                        if (std::any_of(assigns.begin(), assigns.end(), [&](const LocationAssign& a) {
                                return !a.isMember && a.id == c.var;
                            }))
                            continue;
                    } else if (std::any_of(assigns.begin(), assigns.end(), [&](const LocationAssign& a) {
                                   return a.isMember && a.id == c.type &&
                                          a.member == static_cast<uint32_t>(c.member);
                               })) {
                        continue;
                    }
                    ++matches;
                    if (matches == 1) match = &c;
                }
                if (matches == 1 && match) {
                    if (match->member < 0)
                        assigns.push_back({match->var, 0, false, loc});
                    else
                        assigns.push_back({match->type, static_cast<uint32_t>(match->member), true, loc});
                    continue;
                }
                if (matches > 1) {
                    // Signature matching alone cannot tell the candidates apart; the ordered
                    // fallback below settles them (recorded, not guessed ad hoc).
                    ambiguous.push_back({loc, wanted.sig, wanted.pointee});
                    continue;
                }
                // ── Repair 3: no matching vertex output exists at all ─────────────────────────
                // An older slangc can strip the varying from the vertex stage entirely (dead
                // output elimination) while the fragment still reads it: nothing to relocate,
                // so declare a fresh Output variable of the fragment input's pointee type and
                // hand it the location. Its value is undefined (nothing writes it) — that is
                // still strictly better than a failed vkCreateGraphicsPipelines, and drivers
                // only require the interface to line up.
                if (matches == 0 && wanted.pointee != 0) fabricated.push_back({loc, wanted.pointee});
            }
            // ── Order-based disambiguation ─────────────────────────────────────────────────────
            // slang maps an output struct's members to locations in DECLARATION order - the same
            // order the fragment side's flattened inputs carry. When every ambiguous location is
            // one slot wide and the unassigned candidates' shapes match the anchors pairwise IN
            // ORDER, assign them in order. (The lit VSOutput has three vec3 members -
            // fragTexCoord/fragWorldPos/fragVertColor - which signature matching can never tell
            // apart; a slangc that leaves the vertex struct's member locations undecorated then
            // shipped "fragment Input at location 0 without a vertex Output" to
            // vkCreateGraphicsPipelines and every lit pipeline failed on real drivers.)
            if (!ambiguous.empty()) {
                std::vector<const Candidate*> eligible;
                for (const Candidate& c : vsCandidates) {
                    const bool taken = std::any_of(assigns.begin(), assigns.end(),
                                                   [&](const LocationAssign& a) {
                                                       return a.isMember
                                                                  ? (c.member >= 0 && a.id == c.type &&
                                                                     a.member == static_cast<uint32_t>(c.member))
                                                                  : (c.member < 0 && !a.isMember && a.id == c.var);
                                                   });
                    if (!taken) eligible.push_back(&c);
                }
                std::sort(eligible.begin(), eligible.end(), [](const Candidate* a, const Candidate* b) {
                    // ids are allocated in declaration order; within one struct the member index
                    // restores the member order the id sort cannot see
                    return std::tie(a->var, a->member) < std::tie(b->var, b->member);
                });
                bool pairwise = eligible.size() == ambiguous.size();
                for (size_t i = 0; pairwise && i < ambiguous.size(); ++i) {
                    pairwise = eligible[i]->sig == ambiguous[i].sig &&
                               LocationFootprint(m, ambiguous[i].pointee) == 1;
                }
                if (pairwise) {
                    for (size_t i = 0; i < ambiguous.size(); ++i) {
                        const Candidate& c = *eligible[i];
                        if (c.member < 0)
                            assigns.push_back({c.var, 0, false, ambiguous[i].loc});
                        else
                            assigns.push_back({c.type, static_cast<uint32_t>(c.member), true, ambiguous[i].loc});
                    }
                }
            }
            if (!assigns.empty() || !fabricated.empty()) modified = true;
        }

        if (!modified) return false;

        // Fabricated outputs: fresh ids INSIDE the id bound (the header word is bumped), an
        // OpTypePointer{Output, pointee} reused from the module when one exists, and an interface
        // listing on the vertex entry point. Decoration insertion reuses the LocationAssign path.
        struct NewGlobal { uint32_t pointerId = 0, varId = 0, pointee = 0, loc = 0; };
        std::vector<NewGlobal> globals;
        uint32_t idBound = spirv.size() >= 4 ? spirv[3] : 0;
        if (!fabricated.empty() && idBound != 0) {
            for (const Fabricated& f : fabricated) {
                // reuse an existing OpTypePointer -> Output of this pointee when present
                uint32_t pointerId = 0;
                for (const auto& [var, ptr] : m.varPointerType) {
                    if (m.moduleVars.count(var) && m.moduleVars.at(var) == kStorageOutput &&
                        m.pointeeType.count(ptr) && m.pointeeType.at(ptr) == f.pointee) { pointerId = ptr; break; }
                }
                const uint32_t varId = idBound++;
                if (pointerId == 0) pointerId = idBound++;
                globals.push_back({pointerId, varId, f.pointee, f.loc});
                assigns.push_back({varId, 0, false, f.loc}); // Location decoration via the existing path
            }
            spirv[3] = idBound; // the new ids must be inside the module's id bound
        }
        // Add every fabricated var to the vertex entry point's interface list.
        if (!globals.empty()) {
            const uint32_t* vertW = spirv.data() + vert->opcodeIndex + 1;
            const size_t nameWords = LiteralNameWords(vertW, (spirv[vert->opcodeIndex] >> 16) - 1);
            // Merge with Repair 1's replacement when one was recorded for this entry point.
            auto existing = newInterfaces.find(vert->opcodeIndex);
            std::vector<uint32_t> iface;
            if (existing != newInterfaces.end()) {
                iface = std::move(existing->second);
                newInterfaces.erase(existing);
            } else {
                iface.assign(vertW + 2 + nameWords, vertW + 2 + nameWords + vert->interfaceWords);
            }
            for (const NewGlobal& g : globals) iface.push_back(g.varId);
            newInterfaces[vert->opcodeIndex] = std::move(iface);
        }

        std::sort(assigns.begin(), assigns.end(), [](const LocationAssign& a, const LocationAssign& b) {
            if (a.id != b.id) return a.id < b.id;
            if (a.isMember != b.isMember) return !a.isMember; // variable assignments first
            return a.member < b.member;
        });
        std::unordered_map<uint32_t, uint32_t> varAssign;
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> memberAssign;
        for (const LocationAssign& a : assigns) {
            if (a.isMember) memberAssign[{a.id, a.member}] = a.loc;
            else varAssign[a.id] = a.loc;
        }

        // Rebuild the stream with a linear walk (an earlier instruction changing size shifts
        // every later original index, so no index jumping). Entry points are re-emitted with
        // their new interface; assigned Location decorations are re-emitted with the new value;
        // everything else is copied verbatim, so every other word count and id stays untouched.
        std::vector<uint32_t> out;
        out.reserve(spirv.size() + newInterfaces.size() * 8 + assigns.size() * 5);
        for (size_t i = 0; i < 5; ++i) out.push_back(spirv[i]); // header
        size_t i = 5;
        size_t lastAnnotationEnd = 0; // word index in `out` just past the last decoration
        size_t firstFunction = spirv.size();
        for (size_t j = 5; j < spirv.size();) {
            if ((spirv[j] & 0xFFFF) == kOpFunction) { firstFunction = j; break; }
            j += spirv[j] >> 16;
        }
        while (i < spirv.size()) {
            if (i == firstFunction) {
                // types / global variables live right before the functions; the new pointer
                // type precedes its variable, both ahead of the existing function bodies.
                for (const NewGlobal& g : globals) {
                    out.push_back((4u << 16) | kOpTypePointer);
                    out.push_back(g.pointerId);
                    out.push_back(kStorageOutput);
                    out.push_back(g.pointee);
                }
                for (const NewGlobal& g : globals) {
                    out.push_back((4u << 16) | kOpVariable);
                    out.push_back(g.pointerId);
                    out.push_back(g.varId);
                    out.push_back(kStorageOutput);
                }
                firstFunction = spirv.size(); // only once
            }
            const uint32_t count = spirv[i] >> 16;
            const uint32_t opcode = spirv[i] & 0xFFFF;
            auto iface = newInterfaces.find(i);
            if (iface != newInterfaces.end()) {
                const uint32_t* w = spirv.data() + i + 1;
                const size_t nameWords = LiteralNameWords(w, count - 1);
                out.push_back((static_cast<uint32_t>(2 + nameWords + iface->second.size() + 1) << 16) | kOpEntryPoint);
                out.insert(out.end(), w, w + 2 + nameWords);
                out.insert(out.end(), iface->second.begin(), iface->second.end());
            } else if (opcode == kOpDecorate && count == 4 && spirv[i + 2] == kDecoLocation &&
                       varAssign.count(spirv[i + 1])) {
                // rewrite the value operand with the assigned location
                out.push_back(spirv[i]);
                out.push_back(spirv[i + 1]);
                out.push_back(spirv[i + 2]);
                out.push_back(varAssign.at(spirv[i + 1]));
                lastAnnotationEnd = out.size();
            } else if (opcode == kOpMemberDecorate && count == 5 && spirv[i + 3] == kDecoLocation &&
                       memberAssign.count({spirv[i + 1], spirv[i + 2]})) {
                out.push_back(spirv[i]);
                out.push_back(spirv[i + 1]);
                out.push_back(spirv[i + 2]);
                out.push_back(spirv[i + 3]);
                out.push_back(memberAssign.at({spirv[i + 1], spirv[i + 2]}));
                lastAnnotationEnd = out.size();
            } else {
                out.push_back(spirv[i]);
                out.insert(out.end(), spirv.begin() + i + 1, spirv.begin() + i + count);
                if (opcode == kOpDecorate || opcode == kOpMemberDecorate) lastAnnotationEnd = out.size();
            }
            i += count;
        }
        // Inject decorations for assigned locations that had none: OpDecorate for a variable,
        // OpMemberDecorate for a struct member (annotations must stay inside the annotation
        // section, i.e. before the first function).
        for (const LocationAssign& a : assigns) {
            if (a.isMember) {
                if (m.memberLocations.count((static_cast<uint64_t>(a.id) << 32) | a.member)) continue;
                const size_t at = lastAnnotationEnd ? lastAnnotationEnd : out.size();
                out.insert(out.begin() + at,
                           {5u << 16 | kOpMemberDecorate, a.id, a.member, kDecoLocation, a.loc});
                lastAnnotationEnd = at + 5;
            } else {
                if (m.locations.count(a.id)) continue; // existing decoration was rewritten in place
                const size_t at = lastAnnotationEnd ? lastAnnotationEnd : out.size();
                out.insert(out.begin() + at,
                           {4u << 16 | kOpDecorate, a.id, kDecoLocation, a.loc}); // wc 4: opcode+target+deco+value
                lastAnnotationEnd = at + 4;
            }
        }
        spirv.swap(out);
        return true;
    }

    bool SpirvEntryInputLocations(const std::vector<uint32_t>& spirv, const std::string& entryName,
                                  std::vector<uint32_t>& locations) {
        locations.clear();
        if (spirv.size() < 5 || spirv[0] != kSpirvMagic) return false;
        std::unordered_map<uint32_t, uint32_t> storage;   // var id -> storage class
        std::unordered_map<uint32_t, uint32_t> location;  // id -> Location
        std::unordered_set<uint32_t> builtIn;
        std::vector<uint32_t> interface;
        bool foundEntry = false;
        for (size_t i = 5; i < spirv.size();) {
            const uint32_t count = spirv[i] >> 16;
            const uint32_t op = spirv[i] & 0xFFFFu;
            if (count == 0 || i + count > spirv.size()) return false;
            const uint32_t* a = spirv.data() + i + 1; // not &spirv[i + 1]: OpFunctionEnd is the last word, so that index can equal size() (debug-STL assertion)
            if (op == kOpEntryPoint && count >= 4 && !foundEntry) {
                const char* raw = reinterpret_cast<const char*>(a + 2);
                const size_t span = (count - 3) * 4;
                size_t len = 0;
                while (len < span && raw[len] != '\0') ++len;
                if (len < span && entryName == std::string(raw, len) && a[0] == kModelVertex) {
                    foundEntry = true;
                    const size_t nameWords = (len + 1 + 3) / 4;
                    for (size_t k = 2 + nameWords; k < count - 1; ++k) interface.push_back(a[k]);
                }
            } else if (op == kOpDecorate && count >= 3) {
                if (a[1] == kDecoLocation && count >= 4) location[a[0]] = a[2];
                else if (a[1] == kDecoBuiltIn) builtIn.insert(a[0]);
            } else if (op == kOpVariable && count >= 4) {
                storage[a[1]] = a[2];
            }
            i += count;
        }
        if (!foundEntry) return false;
        for (uint32_t id : interface) {
            const auto s = storage.find(id);
            if (s == storage.end() || s->second != kStorageInput || builtIn.count(id)) continue;
            const auto l = location.find(id);
            if (l == location.end()) return false; // struct-typed / unknown layout: don't guess
            locations.push_back(l->second);
        }
        return true;
    }
}
