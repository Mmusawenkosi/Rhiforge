// SPDX-License-Identifier: Apache-2.0
#include "RHI/PipelineCacheBlob.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>

namespace rhi {
    namespace {
        constexpr uint32_t kMagic = 0x43504654u; // 'T''F''P''C' read as little-endian
        constexpr size_t kHeaderBytes = 24;
        constexpr size_t kDriverHeaderBytes = 32; // VkPipelineCacheHeaderVersionOne

        uint64_t Fnv1a64(std::span<const std::byte> data) {
            uint64_t h = 1469598103934665603ull;
            for (const std::byte b : data) {
                h ^= static_cast<uint64_t>(b);
                h *= 1099511628211ull;
            }
            return h;
        }

        template <typename T>
        T Load(const std::byte* p) {
            T v;
            std::memcpy(&v, p, sizeof(T));
            return v;
        }
        template <typename T>
        void Store(std::byte* p, T v) { std::memcpy(p, &v, sizeof(T)); }
    }

    const char* ToString(PipelineCacheLoad result) {
        switch (result) {
            case PipelineCacheLoad::Ok: return "ok";
            case PipelineCacheLoad::Missing: return "no cache file";
            case PipelineCacheLoad::TooSmall: return "file too small";
            case PipelineCacheLoad::BadMagic: return "not a TitanForge pipeline cache";
            case PipelineCacheLoad::BadVersion: return "unsupported cache file version";
            case PipelineCacheLoad::SizeMismatch: return "truncated or oversized file";
            case PipelineCacheLoad::BadChecksum: return "checksum mismatch (corrupt file)";
            case PipelineCacheLoad::IdentityMismatch: return "cache is from a different GPU or driver";
        }
        return "?";
    }

    std::vector<std::byte> WrapPipelineCache(std::span<const std::byte> driverBlob) {
        std::vector<std::byte> out(kHeaderBytes + driverBlob.size());
        Store<uint32_t>(out.data() + 0, kMagic);
        Store<uint32_t>(out.data() + 4, kPipelineCacheFileVersion);
        Store<uint64_t>(out.data() + 8, static_cast<uint64_t>(driverBlob.size()));
        Store<uint64_t>(out.data() + 16, Fnv1a64(driverBlob));
        if (!driverBlob.empty()) std::memcpy(out.data() + kHeaderBytes, driverBlob.data(), driverBlob.size());
        return out;
    }

    PipelineCacheLoad UnwrapPipelineCache(std::span<const std::byte> file, const PipelineCacheIdentity& expected,
                                          std::span<const std::byte>& payload) {
        payload = {};
        if (file.size() < kHeaderBytes) return PipelineCacheLoad::TooSmall;
        if (Load<uint32_t>(file.data() + 0) != kMagic) return PipelineCacheLoad::BadMagic;
        if (Load<uint32_t>(file.data() + 4) != kPipelineCacheFileVersion) return PipelineCacheLoad::BadVersion;
        const uint64_t size = Load<uint64_t>(file.data() + 8);
        if (size > kPipelineCacheMaxBytes || size != file.size() - kHeaderBytes) return PipelineCacheLoad::SizeMismatch;
        const std::span<const std::byte> blob = file.subspan(kHeaderBytes, static_cast<size_t>(size));
        if (Fnv1a64(blob) != Load<uint64_t>(file.data() + 16)) return PipelineCacheLoad::BadChecksum;

        // The driver blob starts with the standard header: size, version (1), vendor, device, UUID.
        if (blob.size() < kDriverHeaderBytes) return PipelineCacheLoad::IdentityMismatch;
        const uint32_t headerSize = Load<uint32_t>(blob.data() + 0);
        const uint32_t headerVersion = Load<uint32_t>(blob.data() + 4);
        const uint32_t vendor = Load<uint32_t>(blob.data() + 8);
        const uint32_t device = Load<uint32_t>(blob.data() + 12);
        if (headerSize < kDriverHeaderBytes || headerVersion != 1 || vendor != expected.vendorId ||
            device != expected.deviceId || std::memcmp(blob.data() + 16, expected.uuid.data(), 16) != 0) {
            return PipelineCacheLoad::IdentityMismatch;
        }
        payload = blob;
        return PipelineCacheLoad::Ok;
    }

    bool ReadWholeFile(const std::string& path, std::vector<std::byte>& out) {
        out.clear();
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const std::streamoff size = in.tellg();
        if (size < 0 || static_cast<uint64_t>(size) > kPipelineCacheMaxBytes + kHeaderBytes) return false;
        out.resize(static_cast<size_t>(size));
        in.seekg(0);
        if (size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size)) { out.clear(); return false; }
        return true;
    }

    bool WriteFileAtomic(const std::string& path, std::span<const std::byte> data) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path target(path);
        if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec); // best effort
        const std::string tmp = path + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            out.flush();
            if (!out) { out.close(); fs::remove(tmp, ec); return false; }
        }
        fs::rename(tmp, target, ec); // replaces an existing file on POSIX and Windows
        if (ec) { fs::remove(tmp, ec); return false; }
        return true;
    }
}
