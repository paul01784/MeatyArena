#pragma once

#include <filesystem>
#include <cstdint>
#include <string>
#include <vector>
#include <optional>

enum class NoticeColour
{
    White,
    Green,
    Red
};

struct ActiveNotice
{
    std::string text;
    NoticeColour colour = NoticeColour::White;
    double ageSeconds = 0.0;
};

namespace Log
{
    void Initialize(const std::filesystem::path& path);
    void Write(const std::string& message);
    void WriteNotice(NoticeColour colour, const std::string& message);
    std::optional<ActiveNotice> GetNotice(double lifetimeSeconds);
    bool UpdateRecent(std::uint64_t& revision, std::vector<std::string>& output);
} // namespace Log
