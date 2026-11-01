#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

class MemoryClient;

namespace RuntimeResolver
{
    struct BuildIdentity
    {
        std::uint64_t gameAssemblyImageSize = 0;
        std::uint32_t gameAssemblyTimestamp = 0;
        std::uint64_t unityPlayerImageSize = 0;
        std::uint32_t unityPlayerTimestamp = 0;
    };

    using ProgressCallback = std::function<void(int current, int total, std::string_view stage)>;
    bool Initialize(MemoryClient& memory, std::string& error, const ProgressCallback& progress = {});
    bool ResolveUnityOffsets(const MemoryClient& memory);
    bool LoadSavedOffsets(const MemoryClient& memory, std::string& error);
    bool SaveOffsets(const MemoryClient& memory, std::string& error);
    bool DetectBuildIdentity(const MemoryClient& memory, BuildIdentity& identity);
    std::string OffsetFilePath();
} 
