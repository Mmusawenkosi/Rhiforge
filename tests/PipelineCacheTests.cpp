#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>

#include "RHI/PipelineCacheBlob.hpp"

using namespace rhi;

namespace {
    PipelineCacheIdentity Identity() {
        PipelineCacheIdentity id;
        id.vendorId = 0x10DE;
        id.deviceId = 0x2684;
        for (size_t i = 0; i < id.uuid.size(); ++i) id.uuid[i] = static_cast<uint8_t>(0xA0 + i);
        return id;
    }

    // A driver blob: the 32-byte VkPipelineCacheHeaderVersionOne followed by opaque data.
    std::vector<std::byte> DriverBlob(const PipelineCacheIdentity& id, size_t extra = 64) {
        std::vector<std::byte> blob(32 + extra, std::byte{0x5A});
        const uint32_t headerSize = 32, headerVersion = 1;
        std::memcpy(blob.data() + 0, &headerSize, 4);
        std::memcpy(blob.data() + 4, &headerVersion, 4);
        std::memcpy(blob.data() + 8, &id.vendorId, 4);
        std::memcpy(blob.data() + 12, &id.deviceId, 4);
        std::memcpy(blob.data() + 16, id.uuid.data(), 16);
        return blob;
    }

    std::string TempPath(const char* name) {
        return (std::filesystem::temp_directory_path() / "titanforge_pcache_tests" / name).string();
    }
}

TEST(PipelineCacheBlob, RoundTripsAndReturnsTheDriverPayload) {
    const auto blob = DriverBlob(Identity());
    const auto file = WrapPipelineCache(blob);
    std::span<const std::byte> payload;
    ASSERT_EQ(UnwrapPipelineCache(file, Identity(), payload), PipelineCacheLoad::Ok);
    ASSERT_EQ(payload.size(), blob.size());
    EXPECT_EQ(std::memcmp(payload.data(), blob.data(), blob.size()), 0);
}

TEST(PipelineCacheBlob, RejectsCorruptTruncatedAndForeignFiles) {
    const auto id = Identity();
    const auto good = WrapPipelineCache(DriverBlob(id));
    std::span<const std::byte> payload;

    EXPECT_EQ(UnwrapPipelineCache({}, id, payload), PipelineCacheLoad::TooSmall);
    EXPECT_TRUE(payload.empty());

    auto badMagic = good;
    badMagic[0] = std::byte{0};
    EXPECT_EQ(UnwrapPipelineCache(badMagic, id, payload), PipelineCacheLoad::BadMagic);

    auto badVersion = good;
    badVersion[4] = std::byte{99};
    EXPECT_EQ(UnwrapPipelineCache(badVersion, id, payload), PipelineCacheLoad::BadVersion);

    auto truncated = good;
    truncated.resize(truncated.size() - 1);
    EXPECT_EQ(UnwrapPipelineCache(truncated, id, payload), PipelineCacheLoad::SizeMismatch);

    auto padded = good;
    padded.push_back(std::byte{0});
    EXPECT_EQ(UnwrapPipelineCache(padded, id, payload), PipelineCacheLoad::SizeMismatch);

    auto flipped = good;
    flipped[flipped.size() - 1] ^= std::byte{0x01}; // one bit of bit-rot in the payload
    EXPECT_EQ(UnwrapPipelineCache(flipped, id, payload), PipelineCacheLoad::BadChecksum);
}

TEST(PipelineCacheBlob, RejectsACacheFromAnotherGpuOrDriver) {
    const auto id = Identity();
    const auto file = WrapPipelineCache(DriverBlob(id));
    std::span<const std::byte> payload;

    auto otherDevice = id;
    otherDevice.deviceId ^= 1;
    EXPECT_EQ(UnwrapPipelineCache(file, otherDevice, payload), PipelineCacheLoad::IdentityMismatch);

    auto otherVendor = id;
    otherVendor.vendorId ^= 1;
    EXPECT_EQ(UnwrapPipelineCache(file, otherVendor, payload), PipelineCacheLoad::IdentityMismatch);

    auto otherDriver = id; // a driver update changes the cache UUID
    otherDriver.uuid[15] ^= 1;
    EXPECT_EQ(UnwrapPipelineCache(file, otherDriver, payload), PipelineCacheLoad::IdentityMismatch);

    // A payload too short to even hold the driver header is not trusted either.
    const std::vector<std::byte> tiny(8, std::byte{1});
    EXPECT_EQ(UnwrapPipelineCache(WrapPipelineCache(tiny), id, payload), PipelineCacheLoad::IdentityMismatch);
}

TEST(PipelineCacheBlob, AtomicWriteReplacesTheFileAndLeavesNoTempFile) {
    const std::string path = TempPath("cache.bin");
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
    std::vector<std::byte> read;
    EXPECT_FALSE(ReadWholeFile(path, read)); // first launch: nothing there

    const auto first = WrapPipelineCache(DriverBlob(Identity(), 16));
    ASSERT_TRUE(WriteFileAtomic(path, first)); // also creates the missing directory
    ASSERT_TRUE(ReadWholeFile(path, read));
    EXPECT_EQ(read, first);

    const auto second = WrapPipelineCache(DriverBlob(Identity(), 200));
    ASSERT_TRUE(WriteFileAtomic(path, second));
    ASSERT_TRUE(ReadWholeFile(path, read));
    EXPECT_EQ(read, second);
    EXPECT_FALSE(std::filesystem::exists(path + ".tmp"));

    std::span<const std::byte> payload;
    EXPECT_EQ(UnwrapPipelineCache(read, Identity(), payload), PipelineCacheLoad::Ok);
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
}

TEST(PipelineCacheBlob, WriteFailsCleanlyWhenThePathIsNotWritable) {
    // A directory where the file should be: the write must report failure, not throw or crash.
    const std::string dir = TempPath("blocked");
    std::filesystem::create_directories(dir);
    const std::vector<std::byte> data(8, std::byte{1});
    EXPECT_FALSE(WriteFileAtomic(dir, data));
    std::filesystem::remove_all(std::filesystem::path(dir).parent_path());
}
