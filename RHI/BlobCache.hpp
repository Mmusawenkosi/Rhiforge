// SPDX-License-Identifier: Apache-2.0
#pragma once

// A keyed on-disk cache of driver / compiler blobs (D3D12 shaders + PSOs, GL program binaries).
// Header-only. The file is accepted only for the exact identity (adapter + driver) that wrote it,
// and only when its checksum matches; anything else starts an empty cache.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rhi {
    inline uint64_t HashBytes(const void* data, size_t size, uint64_t seed = 1469598103934665603ull) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) seed = (seed ^ p[i]) * 1099511628211ull; // FNV-1a
        return seed;
    }
    inline uint64_t HashText(std::string_view text, uint64_t seed = 1469598103934665603ull) {
        const uint64_t size = text.size(); // length first: ("ab","c") != ("a","bc")
        return HashBytes(text.data(), text.size(), HashBytes(&size, sizeof(size), seed));
    }

    class BlobCache {
        public:
        static constexpr uint32_t kMagic = 0x43424C54; // "TLBC"
        static constexpr uint32_t kVersion = 1;
        static constexpr uint64_t kMaxBytes = 256ull * 1024 * 1024;

        std::vector<std::byte> Find(uint64_t key) {
            const std::lock_guard lock(m_mutex);
            const auto it = m_entries.find(key);
            if (it == m_entries.end()) return {};
            ++m_hits;
            return it->second;
        }
        void Store(uint64_t key, const void* data, size_t size) {
            const std::lock_guard lock(m_mutex);
            const auto* p = static_cast<const std::byte*>(data);
            m_entries[key].assign(p, p + size);
            m_dirty = true;
        }
        uint64_t Hits() const { const std::lock_guard lock(m_mutex); return m_hits; }
        size_t Size() const { const std::lock_guard lock(m_mutex); return m_entries.size(); }

        std::vector<std::byte> Serialize(uint64_t identity) const {
            const std::lock_guard lock(m_mutex);
            std::vector<std::byte> out;
            const auto put = [&out](const void* data, size_t size) {
                const auto* p = static_cast<const std::byte*>(data);
                out.insert(out.end(), p, p + size);
            };
            const uint64_t count = m_entries.size();
            put(&kMagic, 4); put(&kVersion, 4); put(&identity, 8); put(&count, 8);
            for (const auto& [key, blob] : m_entries) {
                const uint64_t size = blob.size();
                put(&key, 8); put(&size, 8); put(blob.data(), blob.size());
            }
            const uint64_t sum = HashBytes(out.data(), out.size());
            put(&sum, 8);
            return out;
        }
        // False (and the cache left empty) for a foreign, stale, truncated or corrupt file.
        bool Deserialize(std::span<const std::byte> file, uint64_t identity) {
            const std::lock_guard lock(m_mutex);
            m_entries.clear();
            if (file.size() < 32) return false;
            const size_t end = file.size() - 8;
            uint64_t sum = 0, owner = 0, count = 0;
            uint32_t magic = 0, version = 0;
            std::memcpy(&sum, file.data() + end, 8);
            std::memcpy(&magic, file.data(), 4);
            std::memcpy(&version, file.data() + 4, 4);
            std::memcpy(&owner, file.data() + 8, 8);
            std::memcpy(&count, file.data() + 16, 8);
            if (magic != kMagic || version != kVersion || owner != identity || sum != HashBytes(file.data(), end)) return false;
            size_t at = 24;
            for (uint64_t i = 0; i < count; ++i) {
                uint64_t key = 0, size = 0;
                if (end - at < 16) { m_entries.clear(); return false; }
                std::memcpy(&key, file.data() + at, 8);
                std::memcpy(&size, file.data() + at + 8, 8);
                at += 16;
                if (size > end - at) { m_entries.clear(); return false; }
                m_entries[key].assign(file.begin() + static_cast<std::ptrdiff_t>(at), file.begin() + static_cast<std::ptrdiff_t>(at + size));
                at += size;
            }
            return true;
        }

        bool Load(const std::string& path, uint64_t identity) {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in) return false;
            const auto size = static_cast<uint64_t>(in.tellg());
            if (size > kMaxBytes) return false;
            std::vector<std::byte> data(size);
            in.seekg(0);
            in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
            return in && Deserialize(data, identity);
        }
        // Writes a temp file and renames it: a crash mid-write keeps the old cache.
        void SaveIfDirty(const std::string& path, uint64_t identity) {
            { const std::lock_guard lock(m_mutex); if (!m_dirty || path.empty()) return; }
            const std::vector<std::byte> data = Serialize(identity);
            const std::string temp = path + ".tmp";
            {
                std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
                if (!out) return;
            }
            std::error_code error;
            std::filesystem::rename(temp, path, error);
        }

        private:
        mutable std::mutex m_mutex;
        std::map<uint64_t, std::vector<std::byte>> m_entries;
        uint64_t m_hits = 0;
        bool m_dirty = false;
    };
}
