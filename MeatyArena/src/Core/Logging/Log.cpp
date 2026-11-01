#include "Log.h"

#include <Windows.h>

#include <deque>
#include <chrono>
#include <fstream>
#include <mutex>
#include <utility>

namespace
{
    std::mutex mutex;
    std::filesystem::path path;
    std::deque<std::string> lines;
    std::uint64_t revision = 0;
    constexpr std::size_t MaximumQueuedNotices = 8;
    std::deque<std::pair<std::string, NoticeColour>> noticeQueue;
    std::string noticeText;
    NoticeColour noticeColour = NoticeColour::White;
    std::chrono::steady_clock::time_point noticeStartedAt{};
} // namespace

void Log::Initialize(const std::filesystem::path& outputPath)
{
    std::lock_guard<std::mutex> lock(mutex);
    path = outputPath;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
}

void Log::Write(const std::string& message)
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char stamp[32]{};
    sprintf_s(stamp, "%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
    const std::string line = std::string(stamp) + "  " + message;
    std::lock_guard<std::mutex> lock(mutex);
    lines.push_back(line);
    ++revision;
    if (lines.size() > 250)
        lines.pop_front();
    if (!path.empty())
    {
        std::ofstream file(path, std::ios::app);
        if (file)
            file << line << '\n';
    }
}

void Log::WriteNotice(NoticeColour colour, const std::string& message)
{
    Write(message);
    std::lock_guard<std::mutex> lock(mutex);
    if (noticeQueue.size() >= MaximumQueuedNotices)
        noticeQueue.pop_front();
    noticeQueue.emplace_back(message, colour);
}

std::optional<ActiveNotice> Log::GetNotice(double lifetimeSeconds)
{
    std::lock_guard<std::mutex> lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    const auto startNext = [&]
    {
        if (noticeQueue.empty())
            return false;
        noticeText = std::move(noticeQueue.front().first);
        noticeColour = noticeQueue.front().second;
        noticeQueue.pop_front();
        noticeStartedAt = now;
        return true;
    };

    if (noticeText.empty() && !startNext())
        return std::nullopt;
    double age = std::chrono::duration<double>(now - noticeStartedAt).count();
    if (age >= lifetimeSeconds)
    {
        noticeText.clear();
        noticeColour = NoticeColour::White;
        noticeStartedAt = {};
        if (!startNext())
            return std::nullopt;
        age = 0.0;
    }
    return ActiveNotice{noticeText, noticeColour, age};
}

bool Log::UpdateRecent(std::uint64_t& knownRevision, std::vector<std::string>& output)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (knownRevision == revision)
        return false;
    output.assign(lines.begin(), lines.end());
    knownRevision = revision;
    return true;
}
