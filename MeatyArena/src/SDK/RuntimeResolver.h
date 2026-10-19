#pragma once

#include <functional>
#include <string>
#include <string_view>

class MemoryClient;

namespace RuntimeResolver
{
    using ProgressCallback = std::function<void(int current, int total, std::string_view stage)>;
    bool Initialize(MemoryClient& memory, std::string& error, const ProgressCallback& progress = {});
    bool ResolveUnityOffsets(const MemoryClient& memory);
    bool LoadSavedOffsets(const MemoryClient& memory, std::string& error);
    bool SaveOffsets(const MemoryClient& memory, std::string& error);
    std::string OffsetFilePath();
} 
