#include "MainWindow.h"
#include "../App/Version.h"
#include "../Core/Makcu/Makcu.h"
#include "../Core/Ferrum/Ferrum.h"
#include "../Core/Logging/Log.h"
#include "../Fuser/PlayerDrawing.h"
#include "../Players/TeamColours.h"
#include "../SDK/Offsets.h"
#include "../SDK/RuntimeResolver.h"
#include "IconsFontAwesome7.h"
#include "DisplayMonitors.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cstdio>
#include <cfloat>
#include <filesystem>
#include <sstream>
#include <utility>

namespace
{
    const char* StateName(MemoryConnectionState state)
    {
        switch (state)
        {
        case MemoryConnectionState::Connecting:
            return "Connecting";
        case MemoryConnectionState::WaitingForProcess:
            return "Waiting for process";
        case MemoryConnectionState::Resolving:
            return "Resolving live offsets";
        case MemoryConnectionState::Connected:
            return "Connected";
        case MemoryConnectionState::Failed:
            return "Failed";
        default:
            return "Disconnected";
        }
    }

    ImVec4 StateColour(MemoryConnectionState state)
    {
        if (state == MemoryConnectionState::Connected)
            return ImVec4(0.24f, 0.90f, 0.38f, 1.0f);
        if (state == MemoryConnectionState::Failed)
            return ImVec4(1.0f, 0.28f, 0.28f, 1.0f);
        if (state == MemoryConnectionState::Connecting || state == MemoryConnectionState::WaitingForProcess || state == MemoryConnectionState::Resolving)
            return ImVec4(1.0f, 0.72f, 0.24f, 1.0f);
        return ImVec4(0.62f, 0.62f, 0.62f, 1.0f);
    }

    void SectionTitle(const char* title, const char* description)
    {
        const float width = ImGui::GetContentRegionAvail().x;
        const float labelWidth = ImGui::CalcTextSize(title).x;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float lineY = start.y + ImGui::GetTextLineHeight() * 0.5f;
        const ImU32 lineColor = ImGui::GetColorU32(ImVec4(0.62f, 0.12f, 0.15f, 0.58f));
        ImGui::TextColored(ImVec4(0.94f, 0.22f, 0.25f, 1.0f), "%s", title);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(start.x + labelWidth + 12.0f, lineY), ImVec2(start.x + width, lineY), lineColor, 1.0f);
        if (description && *description)
            ImGui::TextWrapped("%s", description);
        ImGui::Spacing();
    }

    void BeginCard(const char* id, float height = 0.0f)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.066f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.18f, 0.19f, 0.21f, 0.95f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 11.0f));
        ImGuiChildFlags childFlags = ImGuiChildFlags_Border | ImGuiChildFlags_AlwaysUseWindowPadding;
        if (height <= 0.0f)
            childFlags |= ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
        ImGui::BeginChild(id, ImVec2(0.0f, height), childFlags,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
    }

    void EndCard()
    {
        ImGui::EndChild();
    }

    bool CompactSliderFloat(const char* id, float* value, float minimum, float maximum, const char* format, float speed = 0.01f)
    {
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(92.0f);
        bool changed = ImGui::DragFloat("##Value", value, speed, minimum, maximum, format, ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 9.0f);
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::SliderFloat("##Track", value, minimum, maximum, "", ImGuiSliderFlags_NoInput);
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        return changed;
    }

    bool CompactSliderInt(const char* id, int* value, int minimum, int maximum, const char* format)
    {
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(92.0f);
        bool changed = ImGui::DragInt("##Value", value, 1.0f, minimum, maximum, format, ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 9.0f);
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::SliderInt("##Track", value, minimum, maximum, "", ImGuiSliderFlags_NoInput);
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        return changed;
    }

    void StatusBadge(const char* text, const ImVec4& colour)
    {
        const ImVec2 textSize = ImGui::CalcTextSize(text);
        const ImVec2 size(textSize.x + 18.0f, textSize.y + 8.0f);
        const ImVec2 minimum = ImGui::GetCursorScreenPos();
        const ImVec2 maximum(minimum.x + size.x, minimum.y + size.y);
        ImGui::PushID(text);
        ImGui::InvisibleButton("##StatusBadge", size);
        ImGui::PopID();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(minimum, maximum, ImGui::GetColorU32(ImVec4(colour.x * 0.22f, colour.y * 0.22f, colour.z * 0.22f, 0.96f)), 3.0f);
        draw->AddRect(minimum, maximum, ImGui::GetColorU32(ImVec4(colour.x, colour.y, colour.z, 0.48f)), 3.0f);
        draw->AddText(ImVec2(minimum.x + 9.0f, minimum.y + 4.0f), ImGui::GetColorU32(colour), text);
    }

    void DrawCenteredStatus(const ImVec2 center, ImFont* font, float size, const ImVec4 color, const char* text)
    {
        if (!text || !*text)
            return;
        if (!font)
            font = ImGui::GetFont();
        const ImVec2 dimensions = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        ImGui::GetWindowDrawList()->AddText(font, size, ImVec2(center.x - dimensions.x * 0.5f, center.y - dimensions.y * 0.5f), ImGui::GetColorU32(color), text);
    }

    void DrawNotice(ImDrawList& draw, const ImVec2& origin, const ImVec2& size)
    {
        constexpr double HoldSeconds = 5.0;
        constexpr double FadeSeconds = 0.75;
        const auto notice = Log::GetNotice(HoldSeconds + FadeSeconds);
        if (!notice)
            return;

        float opacity = 1.0f;
        if (notice->ageSeconds > HoldSeconds)
            opacity = 1.0f - static_cast<float>((notice->ageSeconds - HoldSeconds) / FadeSeconds);
        opacity = (std::clamp)(opacity, 0.0f, 1.0f);

        std::string text = notice->text;
        constexpr std::size_t MaximumNoticeCharacters = 120;
        if (text.size() > MaximumNoticeCharacters)
            text = text.substr(0, MaximumNoticeCharacters - 3) + "...";
        ImFont* font = ImGui::GetFont();
        const float fontSize = font->FontSize;
        const float maximumTextWidth = (std::max)(40.0f, size.x - 64.0f);
        ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
        while (textSize.x > maximumTextWidth && text.size() > 4)
        {
            text.resize(text.size() - 4);
            text += "...";
            textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
        }
        const ImVec2 boxSize(textSize.x + 36.0f, textSize.y + 24.0f);
        const ImVec2 boxMin(origin.x + (size.x - boxSize.x) * 0.5f, origin.y + size.y - boxSize.y - 10.0f);
        const ImVec2 boxMax(boxMin.x + boxSize.x, boxMin.y + boxSize.y);
        ImU32 textColour = IM_COL32(255, 255, 255, static_cast<int>(255.0f * opacity));
        if (notice->colour == NoticeColour::Red)
            textColour = IM_COL32(255, 62, 68, static_cast<int>(255.0f * opacity));
        else if (notice->colour == NoticeColour::Green)
            textColour = IM_COL32(74, 222, 128, static_cast<int>(255.0f * opacity));
        draw.AddRectFilled(boxMin, boxMax, IM_COL32(54, 5, 9, static_cast<int>(230.0f * opacity)), 9.0f);
        draw.AddRect(boxMin, boxMax, IM_COL32(255, 44, 55, static_cast<int>(255.0f * opacity)), 9.0f, 0, 2.0f);
        draw.AddText(font, fontSize, ImVec2(boxMin.x + 18.0f, boxMin.y + 12.0f), textColour, text.c_str());
    }

    constexpr const char* kAimBoneNames[] = {"Head",         "Neck",          "Upper spine", "Mid spine",  "Lower spine", "Pelvis",      "Left collar", "Right collar",
                                             "Left forearm", "Right forearm", "Left palm",   "Right palm", "Left thigh",  "Right thigh", "Left foot",   "Right foot"};
    constexpr const char* kAimTargetModeNames[] = {"Closest bone", "Fixed bone", "Weighted zones"};
    constexpr const char* kAutoClickModeNames[] = {"Single", "Auto"};

    const char* AimTargetModeName(AimTargetMode mode)
    {
        const int index = (std::clamp)(static_cast<int>(mode), 0, IM_ARRAYSIZE(kAimTargetModeNames) - 1);
        return kAimTargetModeNames[index];
    }

    const char* AutoClickModeName(AutoClickMode mode)
    {
        return mode == AutoClickMode::Single ? "Single" : "Auto";
    }

    std::string VirtualKeyName(int key)
    {
        switch (key)
        {
        case VK_LBUTTON:
            return "Mouse 1";
        case VK_RBUTTON:
            return "Mouse 2";
        case VK_MBUTTON:
            return "Mouse 3";
        case VK_XBUTTON1:
            return "Mouse 4";
        case VK_XBUTTON2:
            return "Mouse 5";
        case VK_LSHIFT:
            return "Left Shift";
        case VK_RSHIFT:
            return "Right Shift";
        case VK_LCONTROL:
            return "Left Control";
        case VK_RCONTROL:
            return "Right Control";
        case VK_LMENU:
            return "Left Alt";
        case VK_RMENU:
            return "Right Alt";
        default:
            break;
        }

        UINT scanCode = MapVirtualKeyA(static_cast<UINT>(key), MAPVK_VK_TO_VSC_EX);
        if (!scanCode)
        {
            char fallback[16]{};
            std::snprintf(fallback, sizeof(fallback), "VK 0x%02X", key & 0xff);
            return fallback;
        }
        LONG keyData = static_cast<LONG>(scanCode << 16);
        if (key == VK_INSERT || key == VK_DELETE || key == VK_HOME || key == VK_END || key == VK_PRIOR || key == VK_NEXT || key == VK_LEFT || key == VK_RIGHT || key == VK_UP ||
            key == VK_DOWN || key == VK_RCONTROL || key == VK_RMENU)
            keyData |= 1 << 24;
        char name[64]{};
        return GetKeyNameTextA(keyData, name, static_cast<int>(sizeof(name))) > 0 ? std::string(name) : "Unknown";
    }

    std::string CompactMonitorLabel(std::string label)
    {
        const std::size_t coordinateStart = label.rfind("  (");
        if (coordinateStart == std::string::npos)
            return label;
        const std::size_t coordinateEnd = label.find(')', coordinateStart);
        if (coordinateEnd != std::string::npos)
            label.erase(coordinateStart, coordinateEnd - coordinateStart + 1);
        return label;
    }
} // namespace

MainWindow::MainWindow(AppConfig& config, ConfigStore& configStore, MemoryClient& memory, PlayerService& players, WorldSource& worldSource, FuserController& fuser)
    : config_(config), configStore_(configStore), memory_(memory), players_(players), worldSource_(worldSource), fuser_(fuser), camera_(memory)
{
    for (const auto& port : MakcuController::EnumerateSerialPorts())
        serialPorts_.push_back(port.portName);
    for (const auto& port : FerrumController::EnumerateSerialPorts())
        if (std::find(serialPorts_.begin(), serialPorts_.end(), port.portName) == serialPorts_.end())
            serialPorts_.push_back(port.portName);
}

void MainWindow::Render()
{
    const MemoryStatus status = memory_.GetStatus();
    if (status.state == MemoryConnectionState::Disconnected || status.state == MemoryConnectionState::Connecting ||
        status.state == MemoryConnectionState::WaitingForProcess || status.state == MemoryConnectionState::Failed)
    {
        automaticOffsetUpdateAttempted_ = false;
        nextCoreOffsetRetry_ = {};
    }

    if (status.state == MemoryConnectionState::Connected && status.moduleBase && status.moduleBase != buildIdentityModuleBase_)
    {
        RuntimeResolver::BuildIdentity identity{};
        if (RuntimeResolver::DetectBuildIdentity(memory_, identity))
        {
            char shortId[16]{};
            char details[96]{};
            std::snprintf(shortId, sizeof(shortId), "%08X", identity.gameAssemblyTimestamp);
            std::snprintf(details, sizeof(details), "GA %08X/%llX | UP %08X/%llX", identity.gameAssemblyTimestamp,
                          static_cast<unsigned long long>(identity.gameAssemblyImageSize), identity.unityPlayerTimestamp,
                          static_cast<unsigned long long>(identity.unityPlayerImageSize));
            gameBuildId_ = shortId;
            gameBuildDetails_ = details;
        }
        else
        {
            gameBuildId_.clear();
            gameBuildDetails_.clear();
        }
        buildIdentityModuleBase_ = status.moduleBase;
    }
    else if (!status.moduleBase)
    {
        buildIdentityModuleBase_ = 0;
        gameBuildId_.clear();
        gameBuildDetails_.clear();
    }

    const bool runtimeIdentityReady = status.state == MemoryConnectionState::Connected && UnityOffsets::RuntimeValidated && !UnityOffsets::Version.empty();
    const std::string runtimeUnityVersion = runtimeIdentityReady ? UnityOffsets::Version : std::string{};
    std::string windowTitle = std::string("MeatyArena ") + AppVersion::Number;
    if (!gameBuildId_.empty())
        windowTitle += " | Arena " + gameBuildId_;
    if (!runtimeUnityVersion.empty())
        windowTitle += " | Unity " + runtimeUnityVersion;
    if (window_ && windowTitle != appliedWindowTitle_)
    {
        SetWindowTextA(window_, windowTitle.c_str());
        appliedWindowTitle_ = std::move(windowTitle);
    }
    const bool wasInRaid = status.state == MemoryConnectionState::Connected && worldSource_.InRaid();
    const bool highRefreshFuser = fuser_.IsRunning() && wasInRaid;

    if (status.state == MemoryConnectionState::Resolving)
        players_.Stop();
    else
        players_.SetSource(&worldSource_);
    players_.Tick(highRefreshFuser ? (std::min)(config_.players.pollIntervalMs, 8) : config_.players.pollIntervalMs);
    const auto now = std::chrono::steady_clock::now();
    const bool inRaid = status.state == MemoryConnectionState::Connected && worldSource_.InRaid();
    const std::uint64_t localPlayerAddress = worldSource_.LocalPlayerAddress();
    const bool raidChanged = inRaid != lastInRaid_;
    const bool localPlayerChanged = localPlayerAddress != lastLocalPlayerAddress_;
    bool localRuntimeChanged = false;
    if (inRaid && Unity::IsValidAddress(localPlayerAddress) && ArenaOffsets::Player::ProceduralWeaponAnimation && ArenaOffsets::Player::HandsController)
    {
        std::uint64_t pwa = 0;
        std::uint64_t hands = 0;
        const bool pwaRead = memory_.TryRead(localPlayerAddress + ArenaOffsets::Player::ProceduralWeaponAnimation, pwa, true);
        const bool handsRead = memory_.TryRead(localPlayerAddress + ArenaOffsets::Player::HandsController, hands, true);
        if (pwaRead && handsRead)
        {
            if (!localPlayerChanged && localRuntimeIdentityReady_ && (pwa != lastLocalPwaAddress_ || hands != lastLocalHandsAddress_))
                localRuntimeChanged = true;
            lastLocalPwaAddress_ = pwa;
            lastLocalHandsAddress_ = hands;
            localRuntimeIdentityReady_ = true;
        }
    }
    else
    {
        lastLocalPwaAddress_ = 0;
        lastLocalHandsAddress_ = 0;
        localRuntimeIdentityReady_ = false;
    }
    if (raidChanged || (inRaid && (localPlayerChanged || localRuntimeChanged)))
    {
        camera_.Invalidate();
        aim_.InvalidateLocalState();
        nextCameraPoll_ = now;
        if (raidChanged)
            Log::WriteNotice(inRaid ? NoticeColour::Green : NoticeColour::White,
                             inRaid ? "Match started; resolving live camera and players." : "Match ended; live state cleared.");
        else if (localRuntimeChanged)
            Log::WriteNotice(NoticeColour::White, "Local weapon/player runtime changed; refreshing camera and fireport.");
        else
            Log::Write("Camera: local player changed; resolving active camera immediately.");
    }
    lastInRaid_ = inRaid;
    lastLocalPlayerAddress_ = localPlayerAddress;
    if (status.state == MemoryConnectionState::Connected && now >= nextCameraPoll_)
    {
        camera_.Tick(cameraError_, localPlayerAddress);
        nextCameraPoll_ = now + std::chrono::milliseconds(camera_.Ready() ? (highRefreshFuser ? 4 : 16) : (inRaid ? 25 : 100));
    }
    if (status.state != MemoryConnectionState::Connected)
        camera_.Invalidate();
    if (status.state == MemoryConnectionState::Connected)
        aim_.Tick(config_.aim, memory_, camera_, players_.GetPlayers(), localPlayerAddress, static_cast<float>(config_.fuser.viewportWidth),
                  static_cast<float>(config_.fuser.viewportHeight));

    ImGui::GetIO().FontGlobalScale = std::clamp(config_.window.textScale, 0.75f, 1.5f);
    ImGui::PushFont(SelectedFont());
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowBgAlpha(inRaid ? config_.window.alpha : 1.0f);
    if (!inRaid)
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 1));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("MeatyArena", nullptr, flags);

    ImGui::SetCursorPos(ImVec2(18.0f, 14.0f));
    ImGui::TextColored(ImVec4(0.95f, 0.19f, 0.23f, 1.0f), "MEATY");
    ImGui::SameLine(0.0f, 3.0f);
    ImGui::TextUnformatted("ARENA");

    if (inRaid)
    {
        ImGui::SetCursorPos(ImVec2(18.0f, 52.0f));
        const ImVec2 contentSize((std::max)(100.0f, ImGui::GetWindowWidth() - 88.0f), (std::max)(100.0f, ImGui::GetWindowHeight() - 64.0f));
        if (ImGui::BeginChild("##MainContent", contentSize, true))
        {
            ImGui::TextDisabled("PLAYER STATUS");
            ImGui::Separator();
            RenderPlayersTab();
        }
        ImGui::EndChild();
    }
    else
        RenderWaitingStatus(status);
    RenderRightMenu();
    char versionLabel[160]{};
    if (!gameBuildId_.empty() && !runtimeUnityVersion.empty())
        std::snprintf(versionLabel, sizeof(versionLabel), "v%s | Arena %s | Unity %s", AppVersion::Number, gameBuildId_.c_str(), runtimeUnityVersion.c_str());
    else if (!gameBuildId_.empty())
        std::snprintf(versionLabel, sizeof(versionLabel), "v%s | Arena %s", AppVersion::Number, gameBuildId_.c_str());
    else
        std::snprintf(versionLabel, sizeof(versionLabel), "v%s", AppVersion::Number);
    const ImVec2 versionSize = ImGui::CalcTextSize(versionLabel);
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - versionSize.x - 12.0f, ImGui::GetWindowHeight() - versionSize.y - 9.0f));
    ImGui::TextDisabled("%s", versionLabel);
    DrawNotice(*ImGui::GetWindowDrawList(), ImGui::GetWindowPos(), ImGui::GetWindowSize());
    ImGui::End();
    if (!inRaid)
        ImGui::PopStyleColor();

    RenderPanel();

    if (fuser_.IsRunning())
        RenderFuserOutput();

    if (status.state == MemoryConnectionState::Connected)
    {
        std::error_code fileError;
        const bool savedOffsetsExist = std::filesystem::exists(RuntimeResolver::OffsetFilePath(), fileError);
        const bool coreOffsetsMissing = ArenaOffsets::Special::TypeInfoTableRva == 0 || !UnityOffsets::RuntimeValidated || !UnityOffsets::NativeLayoutValidated;
        const bool opticOffsetsMissing = ArenaOffsets::ProceduralWeaponAnimation::IsAiming == 0 || !ArenaOffsets::Special::OpticLayoutResolved;
        if (coreOffsetsMissing && now >= nextCoreOffsetRetry_)
        {
            nextCoreOffsetRetry_ = now + std::chrono::seconds(20);
            players_.Stop();
            camera_.Invalidate();
            if (memory_.UpdateOffsetsAsync())
                Log::Write("Resolver: core offsets are unavailable; starting an automatic update. If no remote players are spawned yet, it will retry.");
            else
                Log::Write("Resolver: automatic core-offset update could not start; use Update Offsets to retry.");
        }
        else if (!coreOffsetsMissing && inRaid && !automaticOffsetUpdateAttempted_ && (!savedOffsetsExist || opticOffsetsMissing) && !fileError)
        {
            const auto snapshots = players_.GetPlayers();
            const bool remoteEntityReady = std::any_of(snapshots.begin(), snapshots.end(), [](const PlayerSnapshot& player)
            {
                return player.active && !player.local;
            });
            if (remoteEntityReady)
            {
                automaticOffsetUpdateAttempted_ = true;
                players_.Stop();
                camera_.Invalidate();
                if (memory_.UpdateOffsetsAsync())
                    Log::Write(savedOffsetsExist
                                   ? "Resolver: saved offsets predate ADS/optic support; active match detected, starting one automatic offset update."
                                   : "Resolver: arena-offsets.json is missing; active match and remote entities detected, starting one automatic offset update.");
                else
                    Log::Write("Resolver: automatic offset update could not start; use Update Offsets to retry.");
            }
        }
    }
    ImGui::PopFont();
}

ImFont* MainWindow::SelectedFont() const
{
    const int family = std::clamp(config_.window.fontIndex, 0, 2);
    return fonts_[family][config_.window.fontBold ? 1 : 0];
}

void MainWindow::MoveApplicationToMonitor()
{
    if (!window_)
        return;
    const auto monitors = DisplayMonitors::Enumerate();
    if (monitors.empty())
        return;
    const int index = std::clamp(config_.window.monitorIndex, 0, static_cast<int>(monitors.size()) - 1);
    RECT windowRect{};
    if (!GetWindowRect(window_, &windowRect))
        return;
    const int width = windowRect.right - windowRect.left;
    const int height = windowRect.bottom - windowRect.top;
    const RECT work = monitors[index].workArea;
    SetWindowPos(window_, nullptr, work.left + ((work.right - work.left) - width) / 2, work.top + ((work.bottom - work.top) - height) / 2, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void MainWindow::RenderRightMenu()
{
    constexpr float buttonSize = 42.0f;
    constexpr float top = 12.0f;
    constexpr float step = 48.0f;
    const float x = ImGui::GetWindowWidth() - buttonSize - 10.0f;
    struct Item
    {
        const char* icon;
        const char* tip;
        Panel panel;
    };
    const Item items[] = {{ICON_FA_GEARS, "Settings / Connect", Panel::Settings},
                          {ICON_FA_ARROWS_ROTATE, "Update Offsets", Panel::Offsets},
                          {ICON_FA_TV, "Fuser", Panel::Fuser},
                          {ICON_FA_COMPUTER_MOUSE, "MAKCU / Ferrum", Panel::Devices},
                          {ICON_FA_BUG, "Live diagnostics", Panel::Debug}};
    for (int index = 0; index < IM_ARRAYSIZE(items); ++index)
    {
        ImGui::SetCursorPos(ImVec2(x, top + step * index));
        ImGui::PushID(index);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.94f, 0.22f, 0.25f, 1.0f));
        if (activePanel_ == items[index].panel)
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.09f, 0.12f, 1.0f));
        const bool pressed = ImGui::Button(items[index].icon, ImVec2(buttonSize, buttonSize));
        if (activePanel_ == items[index].panel)
            ImGui::PopStyleColor();
        ImGui::PopStyleColor();
        if (pressed)
            activePanel_ = activePanel_ == items[index].panel ? Panel::None : items[index].panel;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", items[index].tip);
        ImGui::PopID();
    }
}

void MainWindow::RenderPanel()
{
    if (activePanel_ == Panel::None)
        return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const char* title = activePanel_ == Panel::Settings ? "Settings"
                        : activePanel_ == Panel::Offsets ? "Offset Update"
                        : activePanel_ == Panel::Fuser  ? "Fuser"
                        : activePanel_ == Panel::Debug  ? "Debug / Diagnostics"
                                                        : "MAKCU / Ferrum";
    const bool debugPanel = activePanel_ == Panel::Debug;
    const float width = debugPanel ? 780.0f : activePanel_ == Panel::Devices ? 780.0f : activePanel_ == Panel::Fuser ? 600.0f : activePanel_ == Panel::Offsets ? 580.0f : 500.0f;
    const float height = debugPanel ? 680.0f : activePanel_ == Panel::Devices ? 650.0f : activePanel_ == Panel::Fuser ? 450.0f : activePanel_ == Panel::Offsets ? 560.0f : 490.0f;
    if (debugPanel)
    {
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - width - 72.0f, viewport->WorkPos.y + 68.0f), ImGuiCond_Appearing);
        ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Appearing);
    }
    else
    {
        const float menuY = activePanel_ == Panel::Settings ? 12.0f : activePanel_ == Panel::Offsets ? 60.0f : activePanel_ == Panel::Fuser ? 108.0f : 156.0f;
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - width - 60.0f, viewport->WorkPos.y + menuY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    }
    bool open = true;
    const ImGuiWindowFlags panelFlags = ImGuiWindowFlags_NoCollapse | (debugPanel ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoResize);
    if (ImGui::Begin(title, &open, panelFlags))
    {
        switch (activePanel_)
        {
        case Panel::Settings:
            RenderConnectionTab();
            break;
        case Panel::Offsets:
            RenderOffsetsTab();
            break;
        case Panel::Fuser:
            RenderFuserTab();
            break;
        case Panel::Devices:
            RenderDevicesTab();
            break;
        case Panel::Debug:
            RenderDebugTab();
            break;
        default:
            break;
        }
    }
    ImGui::End();
    if (!open)
        activePanel_ = Panel::None;
}

void MainWindow::RenderConnectionTab()
{
    const MemoryStatus status = memory_.GetStatus();
    const bool busy =
        status.state == MemoryConnectionState::Connecting || status.state == MemoryConnectionState::WaitingForProcess || status.state == MemoryConnectionState::Resolving;

    BeginCard("##DmaConnectionCard");
    SectionTitle("DMA connection", "Connect to the configured DMA source and wait for the Arena process.");
    ImGui::BeginDisabled(busy);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.13f, 0.16f, 1.0f));
    if (ImGui::Button("Connect", ImVec2(130.0f, 32.0f)))
        memory_.ConnectAsync(config_.connection);
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Disconnect", ImVec2(130.0f, 32.0f)))
        memory_.Disconnect();
    ImGui::Spacing();
    if (ImGui::Checkbox("Auto connect DMA", &config_.connection.connectOnStartup))
        SaveConfig();

    ImGui::Spacing();
    SectionTitle("Status", nullptr);
    if (ImGui::BeginTable("##ConnectionStatus", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("State");
        ImGui::TableSetColumnIndex(1);
        StatusBadge(StateName(status.state), StateColour(status.state));
        if (status.processId)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("PID");
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", status.processId);
        }
        ImGui::EndTable();
    }
    if (!status.message.empty() && status.message != StateName(status.state))
        ImGui::TextWrapped("%s", status.message.c_str());
    if (status.state == MemoryConnectionState::Connected && !worldSource_.InRaid())
        ImGui::TextDisabled("Waiting for raid data from GameWorld.");
    EndCard();

    ImGui::Spacing();
    BeginCard("##AppearanceCard");
    SectionTitle("Application appearance", nullptr);
    const char* fontNames[] = {"Segoe UI", "Arial", "Tahoma"};
    config_.window.fontIndex = std::clamp(config_.window.fontIndex, 0, 2);
    bool appearanceChanged = false;
    if (ImGui::BeginTable("##AppearanceControls", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Font");
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(160.0f);
        appearanceChanged |= ImGui::Combo("##ApplicationFont", &config_.window.fontIndex, fontNames, IM_ARRAYSIZE(fontNames));
        ImGui::SameLine(0.0f, 18.0f);
        appearanceChanged |= ImGui::Checkbox("Bold", &config_.window.fontBold);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Font scale");
        ImGui::TableSetColumnIndex(1);
        appearanceChanged |= CompactSliderFloat("ApplicationFontScale", &config_.window.textScale, 0.75f, 1.5f, "%.2fx", 0.01f);
        ImGui::EndTable();
    }
    if (appearanceChanged)
        SaveConfig();
    if (!configMessage_.empty())
        ImGui::TextDisabled("%s", configMessage_.c_str());
    EndCard();
}

void MainWindow::RenderOffsetsTab()
{
    const MemoryStatus status = memory_.GetStatus();
    const bool connected = status.state == MemoryConnectionState::Connected;
    const bool resolving = status.state == MemoryConnectionState::Resolving;
    const bool coreOffsetsReady = ArenaOffsets::Special::TypeInfoTableRva != 0 && UnityOffsets::RuntimeValidated && UnityOffsets::NativeLayoutValidated;
    std::error_code offsetFileError;
    const bool savedProfilePresent = ArenaOffsets::Special::TypeInfoTableRva != 0 || std::filesystem::exists(RuntimeResolver::OffsetFilePath(), offsetFileError);

    const char* offsetStatus = "Saved offsets not validated";
    ImVec4 offsetStatusColour = StateColour(status.state);
    if (connected)
    {
        offsetStatus = coreOffsetsReady ? "Offsets ready" : "Resolver required";
        offsetStatusColour = coreOffsetsReady ? ImVec4(0.24f, 0.90f, 0.38f, 1.0f) : ImVec4(1.0f, 0.72f, 0.24f, 1.0f);
    }
    else if (resolving)
    {
        offsetStatus = "Validating saved offsets";
        offsetStatusColour = ImVec4(1.0f, 0.72f, 0.24f, 1.0f);
    }

    BeginCard("##SavedOffsetsCard");
    SectionTitle("Saved offsets", "Connecting validates the saved profile; missing core offsets update automatically.");
    StatusBadge(offsetStatus, offsetStatusColour);
    ImGui::Spacing();
    ImGui::TextWrapped("File: %s", RuntimeResolver::OffsetFilePath().c_str());
    if (ImGui::BeginTable("##SavedOffsetsValues", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        const auto valueRow = [](const char* label, const char* value)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("%s", label);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(value);
        };
        valueRow("Arena build", gameBuildDetails_.empty() ? "not detected" : gameBuildDetails_.c_str());
        char typeInfo[32]{};
        if (ArenaOffsets::Special::TypeInfoTableRva)
            std::snprintf(typeInfo, sizeof(typeInfo), "0x%llX", static_cast<unsigned long long>(ArenaOffsets::Special::TypeInfoTableRva));
        else
            std::snprintf(typeInfo, sizeof(typeInfo), "not resolved");
        valueRow("TypeInfoTable RVA", typeInfo);
        valueRow("Unity version", UnityOffsets::RuntimeValidated && !UnityOffsets::Version.empty() ? UnityOffsets::Version.c_str() : "not resolved");
        valueRow("Unity transform", UnityOffsets::NativeLayoutValidated ? "validated" : "not validated");
        valueRow("ADS sight layout", !connected
                                          ? "not validated"
                                          : (ArenaOffsets::Special::OpticLayoutResolved ? "resolved from metadata" : "update required / guarded fallback"));
        char parentIndices[24]{};
        std::snprintf(parentIndices, sizeof(parentIndices), "0x%X", UnityOffsets::TransformHierarchy::Indices);
        valueRow("Parent indices", parentIndices);
        ImGui::EndTable();
    }
    if (resolving)
        ImGui::TextWrapped("Saved offsets are being checked against the running Arena process.");
    else if (!connected && savedProfilePresent)
        ImGui::TextWrapped("Saved offsets are present, but they have not been validated against a running Arena process. Connect DMA to validate them.");
    else if (!connected)
        ImGui::TextWrapped("No saved offset profile is loaded. Connect DMA and start an active match to create and validate one.");
    else if (!coreOffsetsReady)
        ImGui::TextWrapped("Core offsets are unavailable. Start an active match with remote players spawned; the resolver retries automatically every 20 seconds. You can also run it now below.");
    EndCard();

    ImGui::Spacing();
    BeginCard("##OffsetUpdateCard");
    SectionTitle("Update", "Run inside an active match with remote players spawned.");
    ImGui::TextWrapped("The resolver samples live player bone Transform instances, validates the native hierarchy layout, and saves it to arena-offsets.json.");
    ImGui::BeginDisabled(status.state != MemoryConnectionState::Connected);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.13f, 0.16f, 1.0f));
    if (ImGui::Button("Update Offsets", ImVec2(175.0f, 34.0f)))
    {
        players_.Stop();
        camera_.Invalidate();
        memory_.UpdateOffsetsAsync();
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (!status.message.empty())
        ImGui::TextDisabled("%s", status.message.c_str());
    EndCard();
}

void MainWindow::RenderWaitingStatus(const MemoryStatus& status)
{
    const char* waiting = "Waiting for Match Start";
    if (status.state == MemoryConnectionState::Connecting)
        waiting = "Connecting to DMA";
    else if (status.state == MemoryConnectionState::Disconnected || status.state == MemoryConnectionState::Failed)
        waiting = "Waiting for DMA Connection";
    else if (status.state == MemoryConnectionState::WaitingForProcess)
        waiting = "Waiting for Process";
    else if (status.state == MemoryConnectionState::Resolving)
        waiting = "Resolving Live Offsets";
    else if (status.state == MemoryConnectionState::Connected && ArenaOffsets::Special::TypeInfoTableRva == 0)
        waiting = "Runtime Resolver Required";
    const ImVec2 position = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const ImVec2 center(position.x + size.x * 0.5f, position.y + size.y * 0.5f);
    const float scale = std::clamp(config_.window.textScale, 0.75f, 1.5f);
    DrawCenteredStatus(center, SelectedFont(), 36.0f * scale, ImVec4(1, 0, 0, 1), waiting);
    const bool connectionHint = status.state == MemoryConnectionState::Disconnected || status.state == MemoryConnectionState::Failed;
    if (connectionHint)
        DrawCenteredStatus(ImVec2(center.x, center.y + 42.0f * scale), SelectedFont(), 20.0f * scale, ImVec4(1, 1, 1, 1), "Connect from Settings menu -->");
    const std::string detail = status.state == MemoryConnectionState::Connected && ArenaOffsets::Special::TypeInfoTableRva == 0
                                   ? "Start an active match with remote players. The resolver will retry automatically, or use Update Offsets."
                                   : status.state == MemoryConnectionState::Connected ? players_.GetLastError() : status.message;
    if (!detail.empty())
        DrawCenteredStatus(ImVec2(center.x, center.y + (connectionHint ? 72.0f : 45.0f) * scale), SelectedFont(), 20.0f * scale, ImVec4(1, 1, 1, 1), detail.c_str());
}

void MainWindow::RenderPlayersTab()
{
    std::vector<PlayerSnapshot> snapshots = players_.GetPlayers();
    std::sort(snapshots.begin(), snapshots.end(),
              [](const auto& a, const auto& b)
              {
                  return a.name < b.name;
              });
    int localTeam = -1;
    for (const auto& player : snapshots)
        if (player.local && player.teamId >= 0)
        {
            localTeam = player.teamId;
            break;
        }
    const auto isLocalSide = [localTeam](const PlayerSnapshot& player)
    {
        return player.local || (localTeam >= 0 && player.teamId == localTeam);
    };
    const int activePlayers = static_cast<int>(std::count_if(snapshots.begin(), snapshots.end(),
                                                             [](const auto& p)
                                                             {
                                                                 return p.active;
                                                             }));
    const int bluePlayers = static_cast<int>(std::count_if(snapshots.begin(), snapshots.end(),
                                                           [&](const auto& player)
                                                           {
                                                               return player.active && isLocalSide(player);
                                                           }));
    const int redPlayers = activePlayers - bluePlayers;
    ImGui::TextColored(ImVec4(0.94f, 0.22f, 0.25f, 1.0f), ICON_FA_USERS "  PLAYER INFO");
    ImGui::SameLine();
    ImGui::TextDisabled("%d players | local side is always blue", activePlayers);
    ImGui::Separator();
    const float panelHeight = (std::max)(140.0f, ImGui::GetContentRegionAvail().y - 4.0f);

    if (ImGui::BeginTable("##Teams", 2, ImGuiTableFlags_SizingStretchSame))
    {
        for (const bool blueSide : {false, true})
        {
            ImGui::TableNextColumn();
            ImGui::PushID(blueSide ? 1 : 0);
            ImGui::BeginChild("##TeamPanel", ImVec2(0.0f, panelHeight), true);
            const ImVec4 headingColour = blueSide ? ImVec4(0.27f, 0.59f, 1.0f, 1.0f) : ImVec4(0.96f, 0.25f, 0.29f, 1.0f);
            ImGui::TextColored(headingColour, "TEAM %s  (%d)", blueSide ? "BLUE" : "RED", blueSide ? bluePlayers : redPlayers);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", blueSide ? "local team" : "opponents");
            ImGui::Separator();
            if (ImGui::BeginTable("##TeamPlayers", 1, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Player");
                ImGui::TableHeadersRow();
                for (const auto& player : snapshots)
                {
                    if (!player.active || isLocalSide(player) != blueSide)
                        continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    const ArenaTeams::Colour colour = ArenaTeams::RelativeColour(blueSide);
                    const std::string displayName = PlayerLabels::DisplayName(player);
                    ImGui::TextColored(ImVec4(colour.r / 255.0f, colour.g / 255.0f, colour.b / 255.0f, 1.0f), "%s%s", displayName.c_str(), player.local ? " (you)" : "");
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void MainWindow::RenderFuserTab()
{
    const auto monitors = DisplayMonitors::Enumerate();
    const char* options[] = {"1920x1080", "2560x1440", "3440x1440", "3840x2160"};
    int resolution = 0;
    if (config_.fuser.viewportWidth == 2560 && config_.fuser.viewportHeight == 1440)
        resolution = 1;
    else if (config_.fuser.viewportWidth == 3440 && config_.fuser.viewportHeight == 1440)
        resolution = 2;
    else if (config_.fuser.viewportWidth == 3840 && config_.fuser.viewportHeight == 2160)
        resolution = 3;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f, 10.0f));
    if (ImGui::BeginTable("##FuserColumns", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();
        BeginCard("##FuserWindowCard", 178.0f);
        SectionTitle("Fuser window", nullptr);
        const float actionWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::BeginDisabled(fuser_.IsRunning());
        if (ImGui::Button("Start", ImVec2(actionWidth, 31.0f)))
        {
            fuserPlacementPending_ = true;
            fuser_.Start();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!fuser_.IsRunning());
        if (ImGui::Button("Stop", ImVec2(actionWidth, 31.0f)))
        {
            fuser_.Stop();
            fuserWindowHandle_ = nullptr;
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Status");
        ImGui::SameLine();
        StatusBadge(fuser_.IsRunning() ? "Running" : "Stopped",
                    fuser_.IsRunning() ? ImVec4(0.24f, 0.90f, 0.38f, 1.0f) : ImVec4(0.62f, 0.62f, 0.62f, 1.0f));
        if (ImGui::Checkbox("Start on launch", &config_.fuser.startOnLaunch))
            SaveConfig();
        EndCard();

        ImGui::TableNextColumn();
        BeginCard("##FuserMonitorCard", 178.0f);
        SectionTitle("Monitor", nullptr);
        if (!monitors.empty())
        {
            config_.fuser.monitorIndex = std::clamp(config_.fuser.monitorIndex, 0, static_cast<int>(monitors.size()) - 1);
            const std::string selectedMonitor = CompactMonitorLabel(monitors[config_.fuser.monitorIndex].label);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##FuserMonitor", selectedMonitor.c_str()))
            {
                for (int index = 0; index < static_cast<int>(monitors.size()); ++index)
                {
                    const std::string monitorLabel = CompactMonitorLabel(monitors[index].label);
                    if (ImGui::Selectable(monitorLabel.c_str(), index == config_.fuser.monitorIndex))
                    {
                        config_.fuser.monitorIndex = index;
                        fuserPlacementPending_ = true;
                        SaveConfig();
                    }
                }
                ImGui::EndCombo();
            }
        }
        else
            ImGui::TextDisabled("No monitors detected.");
        if (ImGui::Checkbox("Fullscreen", &config_.fuser.fullscreen))
        {
            fuserPlacementPending_ = true;
            SaveConfig();
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh monitors"))
            fuserPlacementPending_ = true;
        bool backgroundChanged = ImGui::Checkbox("Transparent", &config_.fuser.transparentBackground);
        ImGui::SameLine();
        ImGui::BeginDisabled(config_.fuser.transparentBackground);
        backgroundChanged |= ImGui::ColorEdit3("##FuserBackgroundColour", config_.fuser.backgroundColor.data(), ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        ImGui::EndDisabled();
        if (backgroundChanged)
            SaveConfig();
        EndCard();
        ImGui::EndTable();
    }

    ImGui::Spacing();
    BeginCard("##FuserOutputCard");
    SectionTitle("Output and render", nullptr);
    bool renderChanged = false;
    if (ImGui::BeginTable("##FuserOutputColumns", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableNextColumn();
        ImGui::TextDisabled("PC Resolution (Game)");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##GamePcResolution", &resolution, options, IM_ARRAYSIZE(options)))
        {
            constexpr int widths[] = {1920, 2560, 3440, 3840};
            constexpr int heights[] = {1080, 1440, 1440, 2160};
            config_.fuser.viewportWidth = widths[resolution];
            config_.fuser.viewportHeight = heights[resolution];
            SaveConfig();
        }
        ImGui::TextDisabled("Scale");
        renderChanged |= CompactSliderFloat("FuserScale", &config_.fuser.scale, 0.75f, 2.0f, "%.2fx", 0.01f);

        ImGui::TableNextColumn();
        ImGui::TextDisabled("Overlay elements");
        if (ImGui::BeginTable("##FuserRenderOptions", 2, ImGuiTableFlags_SizingStretchSame))
        {
            ImGui::TableNextColumn();
            renderChanged |= ImGui::Checkbox("Show names", &config_.fuser.showNames);
            renderChanged |= ImGui::Checkbox("Draw fireport", &config_.fuser.drawFireport);
            ImGui::TableNextColumn();
            renderChanged |= ImGui::Checkbox("Show skeleton", &config_.fuser.showSkeleton);
            renderChanged |= ImGui::Checkbox("Draw crosshair", &config_.fuser.drawCrosshair);
            ImGui::EndTable();
        }
        ImGui::EndTable();
    }
    if (renderChanged)
        SaveConfig();
    EndCard();
    ImGui::PopStyleVar();
}

void MainWindow::RenderDevicesTab()
{
    const float pageButtonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f;
    const auto pageButton = [&](const char* icon, const char* label, DevicePage page)
    {
        const bool selected = devicePage_ == page;
        if (selected)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.10f, 0.13f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.58f, 0.14f, 0.17f, 1.0f));
        }
        const std::string text = std::string(icon) + "  " + label;
        if (ImGui::Button(text.c_str(), ImVec2(pageButtonWidth, 38.0f)))
            devicePage_ = page;
        if (selected)
            ImGui::PopStyleColor(2);
    };

    pageButton(ICON_FA_PLUG, "Connection", DevicePage::Connection);
    ImGui::SameLine();
    pageButton(ICON_FA_CROSSHAIRS, "Aim", DevicePage::Aim);
    ImGui::SameLine();
    pageButton(ICON_FA_BUG, "Diagnostics", DevicePage::Diagnostics);
    ImGui::Separator();
    ImGui::Spacing();
    BeginCard("##DevicePageCard");

    const InputDeviceType connectedType = inputDevice.GetConnectedType();
    SerialDeviceType selectedType = config_.device.type == SerialDeviceType::Ferrum ? SerialDeviceType::Ferrum : SerialDeviceType::Makcu;

    if (devicePage_ == DevicePage::Connection)
    {
        bool changed = false;
        SectionTitle("Device", "Select one controller. Disconnect before switching hardware.");
        const auto selectDevice = [&](const char* label, SerialDeviceType type, InputDeviceType inputType)
        {
            const bool selected = selectedType == type;
            const bool locked = connectedType != InputDeviceType::None && connectedType != inputType;
            ImGui::BeginDisabled(locked);
            if (selected)
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.10f, 0.13f, 1.0f));
            if (ImGui::Button(label, ImVec2(220.0f, 42.0f)) && !locked)
            {
                config_.device.type = type;
                selectedType = type;
                changed = true;
            }
            if (selected)
                ImGui::PopStyleColor();
            ImGui::EndDisabled();
        };
        const float selectorWidth = 456.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(0.0f, (ImGui::GetContentRegionAvail().x - selectorWidth) * 0.5f));
        selectDevice("MAKCU", SerialDeviceType::Makcu, InputDeviceType::Makcu);
        ImGui::SameLine(0.0f, 16.0f);
        selectDevice("FERRUM", SerialDeviceType::Ferrum, InputDeviceType::Ferrum);

        ImGui::Spacing();
        SectionTitle("Serial port", "Choose the controller's COM port, then connect and probe its firmware.");
        ImGui::SetNextItemWidth(330.0f);
        if (ImGui::BeginCombo("COM port", config_.device.port.empty() ? "Select a COM port" : config_.device.port.c_str()))
        {
            for (const std::string& port : serialPorts_)
            {
                const bool selected = port == config_.device.port;
                if (ImGui::Selectable(port.c_str(), selected))
                {
                    config_.device.port = port;
                    changed = true;
                }
                if (selected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Scan ports"))
        {
            serialPorts_.clear();
            for (const auto& port : MakcuController::EnumerateSerialPorts())
                serialPorts_.push_back(port.portName);
            for (const auto& port : FerrumController::EnumerateSerialPorts())
                if (std::find(serialPorts_.begin(), serialPorts_.end(), port.portName) == serialPorts_.end())
                    serialPorts_.push_back(port.portName);
        }
        if (serialPorts_.empty())
            ImGui::TextDisabled("No active serial ports found.");
        changed |= ImGui::Checkbox("Connect on startup", &config_.device.connectOnStartup);

        ImGui::Spacing();
        SectionTitle("Connection", nullptr);
        const bool connected = inputDevice.IsConnected();
        ImGui::BeginDisabled(connected || config_.device.port.empty());
        if (ImGui::Button("Connect", ImVec2(150.0f, 32.0f)))
        {
            config_.device.type = selectedType;
            const bool deviceConnected = selectedType == SerialDeviceType::Makcu ? makcu.Connect(config_.device.port.c_str()) : ferrum.Connect(config_.device.port.c_str());
            Log::WriteNotice(deviceConnected ? NoticeColour::Green : NoticeColour::Red,
                             deviceConnected ? std::string(inputDevice.GetConnectedName()) + " connected on " + config_.device.port + "."
                                             : std::string(selectedType == SerialDeviceType::Makcu ? "MAKCU" : "Ferrum") + " connection failed.");
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!connected);
        if (ImGui::Button("Disconnect", ImVec2(150.0f, 32.0f)))
        {
            inputDevice.Disconnect();
            Log::WriteNotice(NoticeColour::White, "Input device disconnected.");
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        const std::string connectionLabel = connected ? std::string(inputDevice.GetConnectedName()) + " connected" : "Disconnected";
        StatusBadge(connectionLabel.c_str(), connected ? ImVec4(0.24f, 0.90f, 0.38f, 1.0f) : ImVec4(0.62f, 0.62f, 0.62f, 1.0f));
        if (changed)
            SaveConfig();
    }
    else if (devicePage_ == DevicePage::Aim)
    {
        bool changed = false;
        SectionTitle("Aim", nullptr);
        const std::string keyLabel = capturingAimKey_ ? "Press a key or mouse button..." : VirtualKeyName(config_.aim.activationKey);
        bool beginKeyCapture = false;
        if (ImGui::BeginTable("##AimPrimaryControls", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 155.0f);
            ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Enabled");
            ImGui::TableSetColumnIndex(1);
            changed |= ImGui::Checkbox("##AimEnabled", &config_.aim.enabled);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Activation key");
            ImGui::TableSetColumnIndex(1);
            ImGui::BeginDisabled(!memory_.KeyboardReady());
            beginKeyCapture = ImGui::Button(keyLabel.c_str(), ImVec2((std::min)(300.0f, ImGui::GetContentRegionAvail().x), 30.0f));
            ImGui::EndDisabled();
            ImGui::EndTable();
        }
        if (beginKeyCapture)
        {
            capturingAimKey_ = true;
            memory_.BeginKeyCapture();
        }
        if (capturingAimKey_)
        {
            if (!memory_.KeyboardReady())
                capturingAimKey_ = false;
            else
            {
                const std::uint32_t key = memory_.GetFirstPressedKey();
                if (key == VK_ESCAPE)
                    capturingAimKey_ = false;
                else if (key != 0)
                {
                    config_.aim.activationKey = static_cast<int>(key);
                    capturingAimKey_ = false;
                    changed = true;
                }
            }
            ImGui::TextDisabled("Press a key on the game PC. Escape cancels.");
        }

        ImGui::BeginDisabled(!config_.aim.enabled);
        if (ImGui::BeginTable("##AimTuningControls", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 155.0f);
            ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Aim radius");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderFloat("AimRadius", &config_.aim.radiusPixels, 10.0f, 600.0f, "%.0f px", 1.0f);
            ImGui::BeginDisabled(config_.aim.autoFire && !config_.aim.autoAimAssist);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Aim strength");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderFloat("AimStrength", &config_.aim.strength, 0.01f, 1.0f, "%.2f", 0.01f);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Maximum step");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderInt("MaximumStep", &config_.aim.maxStepPixels, 1, 100, "%d px");
            ImGui::EndDisabled();
            ImGui::EndTable();
        }

        ImGui::Spacing();
        SectionTitle("Target selection", nullptr);
        config_.aim.targetBoneIndex = (std::clamp)(config_.aim.targetBoneIndex, 0, IM_ARRAYSIZE(kAimBoneNames) - 1);
        int targetMode = static_cast<int>(config_.aim.targetMode);
        int autoClickMode = static_cast<int>(config_.aim.autoClickMode);
        if (ImGui::BeginTable("##AimTargetControls", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 155.0f);
            ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Target mode");
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth((std::min)(280.0f, ImGui::GetContentRegionAvail().x));
            if (ImGui::Combo("##AimTargetMode", &targetMode, kAimTargetModeNames, IM_ARRAYSIZE(kAimTargetModeNames)))
            {
                config_.aim.targetMode = static_cast<AimTargetMode>(targetMode);
                changed = true;
            }
            if (config_.aim.targetMode == AimTargetMode::FixedBone)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Bone");
                ImGui::TableSetColumnIndex(1);
                ImGui::SetNextItemWidth((std::min)(280.0f, ImGui::GetContentRegionAvail().x));
                changed |= ImGui::Combo("##FixedTargetBone", &config_.aim.targetBoneIndex, kAimBoneNames, IM_ARRAYSIZE(kAimBoneNames));
            }
            else if (config_.aim.targetMode == AimTargetMode::WeightedZones)
            {
                const auto zonePercentRow = [&](const char* label, const char* id, int& value, int& otherA, int& otherB)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(label);
                    ImGui::TableSetColumnIndex(1);
                    if (CompactSliderInt(id, &value, 0, 100, "%d%%"))
                    {
                        const int remainder = 100 - value;
                        const int otherTotal = otherA + otherB;
                        if (otherTotal > 0)
                        {
                            otherA = remainder * otherA / otherTotal;
                            otherB = remainder - otherA;
                        }
                        else
                        {
                            otherA = remainder;
                            otherB = 0;
                        }
                        changed = true;
                    }
                };
                zonePercentRow("Head / neck", "HeadZonePercent", config_.aim.headZonePercent, config_.aim.centerZonePercent, config_.aim.lowerZonePercent);
                zonePercentRow("Center body", "CenterZonePercent", config_.aim.centerZonePercent, config_.aim.headZonePercent, config_.aim.lowerZonePercent);
                zonePercentRow("Legs / feet", "LowerZonePercent", config_.aim.lowerZonePercent, config_.aim.headZonePercent, config_.aim.centerZonePercent);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Closeness bias");
                ImGui::TableSetColumnIndex(1);
                changed |= ImGui::Checkbox("Prefer the nearer zone", &config_.aim.zoneProximityBias);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Adjusts the zone roll so a body zone nearer to the fireport reference is more likely.");
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("Base chance");
                ImGui::TableSetColumnIndex(1);
                const int zoneTotal = config_.aim.headZonePercent + config_.aim.centerZonePercent + config_.aim.lowerZonePercent;
                if (zoneTotal > 0)
                    ImGui::TextDisabled("Head %.0f%% | Center %.0f%% | Lower %.0f%%",
                                        100.0f * static_cast<float>(config_.aim.headZonePercent) / static_cast<float>(zoneTotal),
                                        100.0f * static_cast<float>(config_.aim.centerZonePercent) / static_cast<float>(zoneTotal),
                                        100.0f * static_cast<float>(config_.aim.lowerZonePercent) / static_cast<float>(zoneTotal));
                else
                    ImGui::TextDisabled("All zero: nearest available zone");
                if (config_.aim.lowerZonePercent == 0)
                    ImGui::TextDisabled("Legs and feet are excluded.");
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Draw aim FOV");
            ImGui::TableSetColumnIndex(1);
            changed |= ImGui::Checkbox("##DrawAimFov", &config_.aim.drawFov);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Auto Click");
            ImGui::TableSetColumnIndex(1);
            changed |= ImGui::Checkbox("##AutoClick", &config_.aim.autoFire);
            ImGui::BeginDisabled(!config_.aim.autoFire);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Fire mode");
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(150.0f);
            if (ImGui::Combo("##FireMode", &autoClickMode, kAutoClickModeNames, IM_ARRAYSIZE(kAutoClickModeNames)))
            {
                config_.aim.autoClickMode = static_cast<AutoClickMode>(autoClickMode);
                changed = true;
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Aim Assist");
            ImGui::TableSetColumnIndex(1);
            changed |= ImGui::Checkbox("##AimAssist", &config_.aim.autoAimAssist);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Auto hold buffer");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderFloat("AutoHoldBuffer", &config_.aim.autoFireHoldBufferPixels, 0.0f, 40.0f, "+%.0f px", 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Auto fire starts within 6 px, then stays held within 6 px plus this buffer.");
            ImGui::EndDisabled();
            ImGui::EndTable();
        }

        ImGui::Spacing();
        SectionTitle("Mouse calibration", nullptr);
        const bool ferrumSelected = selectedType == SerialDeviceType::Ferrum;
        float& calibrationX = ferrumSelected ? config_.device.ferrumMouseUnitsPerScreenPixelX : config_.device.makcuMouseUnitsPerScreenPixelX;
        float& calibrationY = ferrumSelected ? config_.device.ferrumMouseUnitsPerScreenPixelY : config_.device.makcuMouseUnitsPerScreenPixelY;
        if (ImGui::BeginTable("##MouseCalibrationControls", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, 155.0f);
            ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("X units per pixel");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderFloat("MouseCalibrationX", &calibrationX, 0.001f, 5.0f, "%.4f", 0.001f);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Y units per pixel");
            ImGui::TableSetColumnIndex(1);
            changed |= CompactSliderFloat("MouseCalibrationY", &calibrationY, 0.001f, 5.0f, "%.4f", 0.001f);
            ImGui::EndTable();
        }
        if (ImGui::Button("Reset calibration"))
        {
            calibrationX = calibrationY = 1.0f;
            changed = true;
        }
        ImGui::EndDisabled();

        makcu.mouseUnitsPerScreenPixelX = config_.device.makcuMouseUnitsPerScreenPixelX;
        makcu.mouseUnitsPerScreenPixelY = config_.device.makcuMouseUnitsPerScreenPixelY;
        ferrum.mouseUnitsPerScreenPixelX = config_.device.ferrumMouseUnitsPerScreenPixelX;
        ferrum.mouseUnitsPerScreenPixelY = config_.device.ferrumMouseUnitsPerScreenPixelY;
        const bool aimError = aim_.State() == AimState::MoveFailed || aim_.State() == AimState::AutoFireFailed || aim_.State() == AimState::DeviceDisconnected ||
                              aim_.State() == AimState::CameraUnavailable || aim_.State() == AimState::FireportUnavailable || aim_.State() == AimState::DmaKeyboardUnavailable;
        ImGui::TextDisabled("Status");
        ImGui::SameLine();
        StatusBadge(aim_.StateText(), aimError ? ImVec4(1.0f, 0.35f, 0.35f, 1.0f) : ImVec4(0.62f, 0.62f, 0.62f, 1.0f));
        ImGui::TextDisabled("Aim reference: %s", aim_.Fireport().AimReferenceReady() ? "fireport" : "screen centre fallback");
        ImGui::TextDisabled("Fireport: %s | %s", aim_.Fireport().StateText(), aim_.Fireport().Path());
        if (config_.aim.autoFire)
            ImGui::TextDisabled(
                "Auto Click: %s | %s | assist: %s | distance %.1f px | hold buffer +%.0f px | actions %llu", AutoClickModeName(config_.aim.autoClickMode),
                aim_.AutoHolding() ? "holding" : (aim_.ManualFireHeld() ? "manual hold" : (aim_.AutoPressedThisTick() ? "clicked" : (aim_.AutoAligned() ? "aligned" : "waiting"))),
                config_.aim.autoAimAssist ? "on" : "off", aim_.LastTargetDistancePixels(), config_.aim.autoFireHoldBufferPixels,
                static_cast<unsigned long long>(aim_.AutoHoldCount()));
        ImGui::TextDisabled("Input: %s | key: %s", memory_.KeyboardReady() ? "DMA" : "DMA unavailable", aim_.ActivationHeld() ? "held" : "up");
        if (aim_.LastTarget())
        {
            const int bone = aim_.LastBoneIndex();
            ImGui::TextDisabled("Active target: 0x%llX | %s", static_cast<unsigned long long>(aim_.LastTarget()),
                                bone >= 0 && bone < IM_ARRAYSIZE(kAimBoneNames) ? kAimBoneNames[bone] : "unknown bone");
        }
        if (changed)
            SaveConfig();
    }
    else
    {
        const bool showFerrum = connectedType == InputDeviceType::Ferrum || (connectedType == InputDeviceType::None && selectedType == SerialDeviceType::Ferrum);
        const auto makcuStatus = makcu.GetDiagnostics();
        const auto ferrumStatus = ferrum.GetDiagnostics();
        const bool connected = showFerrum ? ferrumStatus.connected : makcuStatus.connected;
        const std::string& port = showFerrum ? ferrumStatus.connectedPort : makcuStatus.connectedPort;
        const std::uint32_t baud = showFerrum ? ferrumStatus.connectedBaudRate : makcuStatus.connectedBaudRate;
        const std::string& firmware = showFerrum ? ferrumStatus.firmwareVersion : makcuStatus.firmwareVersion;
        const std::string& reply = showFerrum ? ferrumStatus.lastReply : makcuStatus.lastReply;
        const std::string& error = showFerrum ? ferrumStatus.lastError : makcuStatus.lastError;

        SectionTitle("Device diagnostics", showFerrum ? "Ferrum controller" : "MAKCU controller");
        StatusBadge(connected ? "Connected" : "Disconnected",
                    connected ? ImVec4(0.24f, 0.90f, 0.38f, 1.0f) : ImVec4(0.62f, 0.62f, 0.62f, 1.0f));
        ImGui::Text("Port: %s", port.empty() ? "-" : port.c_str());
        ImGui::Text("Baud: %u", baud);
        ImGui::Text("Firmware: %s", firmware.empty() ? "-" : firmware.c_str());
        ImGui::BeginDisabled(!connected);
        if (ImGui::Button("Refresh diagnostics", ImVec2(180.0f, 30.0f)))
            deviceTestMessage_ = (showFerrum ? ferrum.RefreshDiagnostics() : makcu.RefreshDiagnostics()) ? "Diagnostics refreshed." : "Diagnostics refresh failed.";
        ImGui::SameLine();
        if (ImGui::Button("Test mouse movement", ImVec2(180.0f, 30.0f)))
            deviceTestMessage_ = (showFerrum ? ferrum.TestMouseMovement() : makcu.TestMouseMovement()) ? "Mouse movement test completed." : "Mouse movement test failed.";
        ImGui::EndDisabled();
        if (!deviceTestMessage_.empty())
            ImGui::TextDisabled("%s", deviceTestMessage_.c_str());
        if (!reply.empty())
        {
            ImGui::Spacing();
            ImGui::TextWrapped("Last reply: %s", reply.c_str());
        }
        if (!error.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Last error: %s", error.c_str());

        ImGui::Spacing();
        SectionTitle("Aim state", nullptr);
        ImGui::Text("Enabled: %s", config_.aim.enabled ? "Yes" : "No");
        ImGui::Text("Aim reference: %s", aim_.Fireport().AimReferenceReady() ? "Fireport" : "Screen centre fallback");
        ImGui::Text("Draw aim FOV: %s", config_.aim.drawFov ? "Yes" : "No");
        ImGui::Text("Draw fireport: %s", config_.fuser.drawFireport ? "Yes" : "No");
        ImGui::Text("Draw crosshair: %s", config_.fuser.drawCrosshair ? "Yes" : "No");
        ImGui::Text("Auto Click: %s%s | assist: %s | aligned: %s | holding: %s | actions: %llu", config_.aim.autoFire ? "Yes, " : "No",
                    config_.aim.autoFire ? AutoClickModeName(config_.aim.autoClickMode) : "", config_.aim.autoAimAssist ? "Yes" : "No", aim_.AutoAligned() ? "Yes" : "No",
                    aim_.AutoHolding() ? "Yes" : "No", static_cast<unsigned long long>(aim_.AutoHoldCount()));
        ImGui::Text("Activation: %s", VirtualKeyName(config_.aim.activationKey).c_str());
        if (config_.aim.targetMode == AimTargetMode::FixedBone)
            ImGui::Text("Target mode: Fixed bone (%s)", kAimBoneNames[(std::clamp)(config_.aim.targetBoneIndex, 0, IM_ARRAYSIZE(kAimBoneNames) - 1)]);
        else if (config_.aim.targetMode == AimTargetMode::WeightedZones)
            ImGui::Text("Target mode: Weighted zones (H %d / C %d / L %d)%s", config_.aim.headZonePercent, config_.aim.centerZonePercent, config_.aim.lowerZonePercent,
                        config_.aim.zoneProximityBias ? " + closeness bias" : "");
        else
            ImGui::Text("Target mode: Closest bone");
        ImGui::Text("Camera: %s", camera_.Ready() ? "Ready" : "Unavailable");
        ImGui::Text("DMA keyboard: %s", memory_.KeyboardStatus().c_str());
        ImGui::Text("DMA key-state address: 0x%llX", static_cast<unsigned long long>(memory_.KeyboardAddress()));
        ImGui::Text("Live status: %s", aim_.StateText());
        ImGui::Text("Activation held through DMA: %s", aim_.ActivationFromDma() ? "Yes" : "No");
        ImGui::Text("Projected candidates: %d", aim_.ProjectedCandidates());
        ImGui::Text("Last movement: %d, %d", aim_.LastMoveX(), aim_.LastMoveY());
    }
    EndCard();
}

void MainWindow::RenderDebugTab()
{
    const MemoryStatus status = memory_.GetStatus();
    Log::UpdateRecent(debugLogRevision_, debugLogs_);
    const auto& logs = debugLogs_;
    const auto players = players_.GetPlayers();
    const double failureRate = status.readOperations ? 100.0 * static_cast<double>(status.readFailures) / static_cast<double>(status.readOperations) : 0.0;

    if (ImGui::BeginTable("##DebugTopColumns", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Connection", ImGuiTableColumnFlags_WidthStretch, 0.38f);
        ImGui::TableSetupColumn("Runtime", ImGuiTableColumnFlags_WidthStretch, 0.62f);
        ImGui::TableNextColumn();
        BeginCard("##DebugConnectionCard");
    SectionTitle("Live connection", "Current values update while the DMA worker runs.");
    if (ImGui::BeginTable("##DebugConnection", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        const auto row = [](const char* label, const char* format, auto value)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("%s", label);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text(format, value);
        };
        row("State", "%s", StateName(status.state));
        row("PID", "%u", status.processId);
        row("GameAssembly base", "0x%016llX", static_cast<unsigned long long>(status.moduleBase));
        row("GameAssembly size", "%llu bytes", static_cast<unsigned long long>(status.moduleSize));
        row("Read operations", "%llu", static_cast<unsigned long long>(status.readOperations));
        row("Bytes returned", "%llu", static_cast<unsigned long long>(status.readBytes));
        row("Read failures", "%llu", static_cast<unsigned long long>(status.readFailures));
        row("Failure rate", "%.2f%%", failureRate);
        ImGui::EndTable();
    }
    ImGui::TextWrapped("Status: %s", status.message.c_str());
        EndCard();

        ImGui::TableNextColumn();
        BeginCard("##DebugRuntimeCard");
    SectionTitle("Resolved runtime", "Zero means that stage has not resolved yet.");
    ImGui::Text("Application: MeatyArena %s", AppVersion::Number);
    ImGui::Text("Arena build identity: %s", gameBuildDetails_.empty() ? "not detected" : gameBuildDetails_.c_str());
    ImGui::Text("Unity runtime: %s", UnityOffsets::RuntimeValidated && !UnityOffsets::Version.empty() ? UnityOffsets::Version.c_str() : "not resolved");
    ImGui::Text("Offset profile: %s", ArenaOffsets::Special::TypeInfoTableRva && UnityOffsets::RuntimeValidated && UnityOffsets::NativeLayoutValidated
                                            ? "live validated"
                                            : "resolver required");
    ImGui::Text("ADS sight layout: %s", ArenaOffsets::Special::OpticLayoutResolved ? "metadata resolved" : "guarded fallback");
    if (ImGui::BeginTable("##DebugRuntime", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        const auto hexRow = [](const char* label, std::uint64_t value)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("%s", label);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("0x%llX", static_cast<unsigned long long>(value));
        };
        hexRow("TypeInfoTable RVA", ArenaOffsets::Special::TypeInfoTableRva);
        hexRow("GamePlayerOwner type index", ArenaOffsets::Special::GamePlayerOwnerTypeIndex);
        hexRow("CameraManager.get_Instance RVA", ArenaOffsets::CameraManager::GetInstanceRva);
        hexRow("Unity AllCameras RVA", UnityOffsets::AllCamerasRva);
        hexRow("AllCameras object offset", UnityOffsets::GoObjectClass);
        hexRow("GameObject name offset", UnityOffsets::GoName);
        hexRow("Camera view matrix", UnityOffsets::Camera::ViewMatrix);
        hexRow("Camera FOV", UnityOffsets::Camera::Fov);
        hexRow("Camera aspect", UnityOffsets::Camera::AspectRatio);
        hexRow("World address", worldSource_.WorldAddress());
        hexRow("Active camera address", camera_.Address());
        hexRow("FPS camera address", camera_.FpsAddress());
        hexRow("Optic camera address", camera_.OpticAddress());
        hexRow("DMA keyboard address", memory_.KeyboardAddress());
        ImGui::EndTable();
    }
    ImGui::Text("Camera source: %s | ADS: %s | optic zoom: %.2fx", camera_.UsingOptic() ? "Optic" : "FPS fallback", camera_.Ads() ? "Yes" : "No",
                camera_.Magnification());
    ImGui::TextWrapped("Optic state: %s", camera_.OpticStatus().c_str());
    ImGui::Text("ADS offsets: aiming 0x%X | optics 0x%X | current sight 0x%X", ArenaOffsets::ProceduralWeaponAnimation::IsAiming,
                ArenaOffsets::ProceduralWeaponAnimation::Optics, ArenaOffsets::OpticCameraManager::CurrentOpticSight);
    ImGui::TextWrapped("DMA keyboard: %s", memory_.KeyboardStatus().c_str());
        EndCard();
        ImGui::EndTable();
    }

    ImGui::Spacing();
    BeginCard("##DebugFireportCard");
    SectionTitle("Fireport aim", "Live local weapon transform used as the aim reference.");
    const auto& fireport = aim_.Fireport();
    ImGui::Text("State: %s | path: %s", fireport.StateText(), fireport.Path());
    ImGui::Text("Local player: 0x%llX | hands: 0x%llX | transform: 0x%llX", static_cast<unsigned long long>(fireport.LocalPlayer()),
                static_cast<unsigned long long>(fireport.HandsController()), static_cast<unsigned long long>(fireport.TransformAddress()));
    const auto& fireportOrigin = fireport.Origin();
    const auto& fireportForward = fireport.Forward();
    const auto& fireportReference = fireport.AimReference();
    ImGui::Text("Origin: %.3f, %.3f, %.3f | forward: %.3f, %.3f, %.3f", fireportOrigin.x, fireportOrigin.y, fireportOrigin.z, fireportForward.x, fireportForward.y,
                fireportForward.z);
    ImGui::Text("Screen reference: %.1f, %.1f", fireportReference.x, fireportReference.y);
    ImGui::Text("Auto Click: %s%s | assist: %s | aligned: %s | holding: %s | target distance: %.2f px | actions: %llu", config_.aim.autoFire ? "Enabled, " : "Disabled",
                config_.aim.autoFire ? AutoClickModeName(config_.aim.autoClickMode) : "", config_.aim.autoAimAssist ? "Enabled" : "Disabled", aim_.AutoAligned() ? "Yes" : "No",
                aim_.AutoHolding() ? "Yes" : "No", aim_.LastTargetDistancePixels(), static_cast<unsigned long long>(aim_.AutoHoldCount()));
    ImGui::Text("Offsets: Player hands 0x%X | PWA 0x%X | bones 0x%X", ArenaOffsets::Player::HandsController, ArenaOffsets::Player::ProceduralWeaponAnimation,
                ArenaOffsets::Player::PlayerBones);
    ImGui::Text("Firearm: fireport 0x%X | gun base 0x%X | firearms 0x%X", ArenaOffsets::FirearmController::Fireport, ArenaOffsets::FirearmController::GunBaseTransform,
                ArenaOffsets::FirearmController::Firearms);
    EndCard();

    ImGui::Spacing();
    BeginCard("##DebugWorkersCard");
    SectionTitle("Workers", nullptr);
    ImGui::Text("Players: %llu | successful polls: %llu | failed polls: %llu | last poll: %.2f ms", static_cast<unsigned long long>(players.size()),
                static_cast<unsigned long long>(players_.GetSuccessfulSamples()), static_cast<unsigned long long>(players_.GetFailedSamples()), players_.GetLastPollMs());
    if (!players_.GetLastError().empty())
        ImGui::TextWrapped("Player worker: %s", players_.GetLastError().c_str());
    ImGui::Text("Camera: %s | switches: %llu | rejected samples: %llu%s", camera_.Ready() ? "Ready" : "Unavailable", static_cast<unsigned long long>(camera_.CameraSwitches()),
                static_cast<unsigned long long>(camera_.RejectedSamples()), camera_.HoldingPreviousFrame() ? " | holding last valid matrix" : "");
    if (!cameraError_.empty())
        ImGui::TextWrapped("Camera worker: %s", cameraError_.c_str());

    if (ImGui::BeginTable("##DebugPlayers", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Player");
        ImGui::TableSetupColumn("Position source");
        ImGui::TableSetupColumn("Position");
        ImGui::TableSetupColumn("Head");
        ImGui::TableSetupColumn("Transform");
        ImGui::TableSetupColumn("Skeleton");
        ImGui::TableHeadersRow();
        for (const auto& player : players)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            const std::string displayName = PlayerLabels::DisplayName(player);
            ImGui::TextUnformatted(displayName.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(!player.hasPosition ? "pending" : player.positionFromBones ? "bones" : "cached transform");
            ImGui::TableSetColumnIndex(2);
            if (player.hasPosition)
                ImGui::Text("%.2f, %.2f, %.2f", player.x, player.y, player.z);
            else
                ImGui::TextDisabled("0, 0, 0 sentinel");
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(player.hasHead ? "ready" : "pending");
            ImGui::TableSetColumnIndex(4);
            ImGui::Text("stage %u / 6, idx %u", player.transformStage, player.transformIndex);
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%u/8 %u bones | c%u h%u i%u a%u g%u max%u", player.skeletonStage, player.readyBones, player.skeletonComponents, player.skeletonHierarchies,
                        player.skeletonIndices, player.skeletonArrays, player.skeletonReadyGroups, player.skeletonMaxIndex);
        }
        ImGui::EndTable();
    }
    EndCard();

    ImGui::Spacing();
    BeginCard("##DebugLogCard");
    SectionTitle("Event log", "This is also written to logs/meatyarena.log in the application folder.");
    ImGui::Checkbox("Auto-scroll", &debugAutoScroll_);
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_COPY "  Copy diagnostics"))
    {
        std::ostringstream report;
        report << "MeatyArena " << AppVersion::Number << " diagnostics\nArena build: " << (gameBuildDetails_.empty() ? "not detected" : gameBuildDetails_)
               << "\nUnity runtime: " << (UnityOffsets::RuntimeValidated && !UnityOffsets::Version.empty() ? UnityOffsets::Version : "not resolved")
               << "\nState: " << StateName(status.state) << "\nStatus: " << status.message << "\nPID: " << status.processId
               << "\nGameAssembly: 0x" << std::hex << std::uppercase << status.moduleBase << " size 0x" << status.moduleSize << "\nTypeInfoTable RVA: 0x"
               << ArenaOffsets::Special::TypeInfoTableRva << "\nReads: " << std::dec << status.readOperations << " (" << status.readFailures << " failures)\n";
        report << "\nPlayers:\n";
        report << "\nFireport: " << fireport.StateText() << " path=" << fireport.Path() << " local=0x" << std::hex << fireport.LocalPlayer() << " hands=0x"
               << fireport.HandsController() << " transform=0x" << fireport.TransformAddress() << std::dec << " origin=(" << fireportOrigin.x << ", " << fireportOrigin.y << ", "
               << fireportOrigin.z << ") forward=(" << fireportForward.x << ", " << fireportForward.y << ", " << fireportForward.z << ") screen=(" << fireportReference.x << ", "
               << fireportReference.y << ")\n";
        for (const auto& player : players)
            report << PlayerLabels::DisplayName(player) << ": side=" << player.side << " ai=" << (player.isAI ? "yes" : "no")
                   << ", position=" << (player.hasPosition ? (player.positionFromBones ? "bones" : "cached") : "pending") << " (" << player.x << ", " << player.y
                   << ", " << player.z << ")"
                   << ", transform=" << static_cast<unsigned>(player.transformStage) << "/6 idx=" << player.transformIndex
                   << ", skeleton=" << static_cast<unsigned>(player.skeletonStage) << "/8 bones=" << player.readyBones << " components=" << player.skeletonComponents
                   << " hierarchies=" << player.skeletonHierarchies << " indices=" << player.skeletonIndices << " arrays=" << player.skeletonArrays
                   << " groups=" << player.skeletonReadyGroups << " maxIndex=" << player.skeletonMaxIndex << '\n';
        report << "\nLog:\n";
        for (const auto& line : logs)
            report << line << '\n';
        ImGui::SetClipboardText(report.str().c_str());
    }
    const float logHeight = (std::max)(130.0f, ImGui::GetContentRegionAvail().y);
    if (ImGui::BeginChild("##DebugLog", ImVec2(0.0f, logHeight), true, ImGuiWindowFlags_HorizontalScrollbar))
    {
        const bool wasAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(logs.size()));
        while (clipper.Step())
            for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                ImGui::TextUnformatted(logs[static_cast<std::size_t>(index)].c_str());
        if (debugAutoScroll_ && wasAtBottom)
            ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    EndCard();
}

void MainWindow::RenderFuserOutput()
{
    const auto monitors = DisplayMonitors::Enumerate();
    if (!monitors.empty())
    {
        const int index = std::clamp(config_.fuser.monitorIndex, 0, static_cast<int>(monitors.size()) - 1);
        const RECT bounds = monitors[index].bounds;
        if (config_.fuser.fullscreen)
        {
            ImGui::SetNextWindowPos(ImVec2(static_cast<float>(bounds.left), static_cast<float>(bounds.top)), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(static_cast<float>(bounds.right - bounds.left), static_cast<float>(bounds.bottom - bounds.top)), ImGuiCond_Always);
            fuserPlacementPending_ = false;
        }
        else if (fuserPlacementPending_)
        {
            const float width = (std::min)(960.0f, static_cast<float>(bounds.right - bounds.left));
            const float height = (std::min)(540.0f, static_cast<float>(bounds.bottom - bounds.top));
            ImGui::SetNextWindowPos(ImVec2(bounds.left + (bounds.right - bounds.left - width) * 0.5f, bounds.top + (bounds.bottom - bounds.top - height) * 0.5f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
            fuserPlacementPending_ = false;
        }
    }
    else
        ImGui::SetNextWindowSize(ImVec2(960.0f, 540.0f), ImGuiCond_FirstUseEver);
    bool open = fuser_.IsRunning();
    ImGuiWindowClass outputClass;
    outputClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    ImGui::SetNextWindowClass(&outputClass);
    ImGui::SetNextWindowBgAlpha(config_.fuser.transparentBackground ? 0.0f : 1.0f);
    const auto& background = config_.fuser.backgroundColor;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(background[0], background[1], background[2], 1.0f));
    const ImGuiWindowFlags flags = config_.fuser.fullscreen ? ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings
                                                            : ImGuiWindowFlags_NoCollapse;
    const ImGuiWindowFlags backgroundFlags =
        config_.fuser.transparentBackground ? ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings : 0;
    if (ImGui::Begin("MeatyArena Fuser Output", config_.fuser.fullscreen || config_.fuser.transparentBackground ? nullptr : &open, flags | backgroundFlags))
    {
        ImGuiViewport* outputViewport = ImGui::GetWindowViewport();
        HWND outputWindow = static_cast<HWND>(outputViewport->PlatformHandle);
        if (outputWindow && outputWindow != window_ && (outputWindow != fuserWindowHandle_ || fuserTransparencyApplied_ != config_.fuser.transparentBackground))
        {
            LONG_PTR style = GetWindowLongPtrW(outputWindow, GWL_EXSTYLE);
            if (config_.fuser.transparentBackground)
            {
                SetWindowLongPtrW(outputWindow, GWL_EXSTYLE, style | WS_EX_LAYERED);
                SetLayeredWindowAttributes(outputWindow, RGB(0, 0, 0), 0, LWA_COLORKEY);
            }
            else
                SetWindowLongPtrW(outputWindow, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
            SetWindowPos(outputWindow, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            fuserWindowHandle_ = outputWindow;
            fuserTransparencyApplied_ = config_.fuser.transparentBackground;
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("##FuserCanvas", size);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
        char fpsText[32]{};
        std::snprintf(fpsText, sizeof(fpsText), "FPS %.1f", fuserOutputFps_);
        const ImVec2 fpsSize = ImGui::CalcTextSize(fpsText);
        draw->AddText(ImVec2(origin.x + size.x - fpsSize.x - 12.0f, origin.y + 10.0f), IM_COL32(240, 240, 238, 220), fpsText);
        const bool liveProjection = worldSource_.InRaid() && camera_.Ready();
        if (!liveProjection)
        {
            const char* inactive = "Window inactive";
            ImFont* font = ImGui::GetFont();
            const float fontSize = 20.0f;
            const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, inactive);
            draw->AddText(font, fontSize, ImVec2(origin.x + (size.x - textSize.x) * 0.5f, origin.y + 12.0f), IM_COL32(240, 240, 238, 255), inactive);
        }
        else
        {
            FuserDrawing::DrawPlayers(*draw, origin, size, camera_, players_.GetPlayers(), config_.fuser);

            const float sourceWidth = static_cast<float>(config_.fuser.viewportWidth);
            const float sourceHeight = static_cast<float>(config_.fuser.viewportHeight);
            const float scaleX = sourceWidth > 0.0f ? size.x / sourceWidth : 1.0f;
            const float scaleY = sourceHeight > 0.0f ? size.y / sourceHeight : 1.0f;
            const float overlayScale = (scaleX + scaleY) * 0.5f;
            Unity::Vector2 aimPoint{sourceWidth * 0.5f, sourceHeight * 0.5f};
            if (aim_.Fireport().AimReferenceReady())
                aimPoint = aim_.Fireport().AimReference();
            const ImVec2 aimScreen(origin.x + aimPoint.x * scaleX, origin.y + aimPoint.y * scaleY);

            if (config_.aim.enabled && config_.aim.drawFov)
                draw->AddCircle(aimScreen, config_.aim.radiusPixels * overlayScale, IM_COL32(245, 65, 72, 210), 96, 1.5f);

            if (config_.fuser.drawFireport && aim_.Fireport().AimReferenceReady())
            {
                const ImU32 fireportColour = IM_COL32(55, 225, 225, 235);
                Unity::Vector2 barrelPoint{};
                if (camera_.WorldToScreen(aim_.Fireport().Origin(), barrelPoint, sourceWidth, sourceHeight))
                {
                    const ImVec2 barrelScreen(origin.x + barrelPoint.x * scaleX, origin.y + barrelPoint.y * scaleY);
                    draw->AddLine(barrelScreen, aimScreen, fireportColour, 1.75f);
                    draw->AddCircleFilled(barrelScreen, 2.5f, fireportColour);
                }
            }

            if (config_.fuser.drawCrosshair)
            {
                constexpr float CrosshairGap = 3.0f;
                constexpr float CrosshairArmLength = 8.0f;
                constexpr float CrosshairThickness = 1.5f;
                const ImU32 crosshairColour = IM_COL32(245, 245, 242, 235);
                const float outer = CrosshairGap + CrosshairArmLength;
                draw->AddLine(ImVec2(aimScreen.x - outer, aimScreen.y), ImVec2(aimScreen.x - CrosshairGap, aimScreen.y), crosshairColour, CrosshairThickness);
                draw->AddLine(ImVec2(aimScreen.x + CrosshairGap, aimScreen.y), ImVec2(aimScreen.x + outer, aimScreen.y), crosshairColour, CrosshairThickness);
                draw->AddLine(ImVec2(aimScreen.x, aimScreen.y - outer), ImVec2(aimScreen.x, aimScreen.y - CrosshairGap), crosshairColour, CrosshairThickness);
                draw->AddLine(ImVec2(aimScreen.x, aimScreen.y + CrosshairGap), ImVec2(aimScreen.x, aimScreen.y + outer), crosshairColour, CrosshairThickness);
            }

            if (config_.aim.enabled)
            {
                char targetMode[96]{};
                if (config_.aim.targetMode == AimTargetMode::FixedBone)
                    std::snprintf(targetMode, sizeof(targetMode), "Fixed: %s",
                                  kAimBoneNames[(std::clamp)(config_.aim.targetBoneIndex, 0, IM_ARRAYSIZE(kAimBoneNames) - 1)]);
                else if (config_.aim.targetMode == AimTargetMode::WeightedZones)
                    std::snprintf(targetMode, sizeof(targetMode), "Zones H%d/C%d/L%d%s", config_.aim.headZonePercent, config_.aim.centerZonePercent,
                                  config_.aim.lowerZonePercent, config_.aim.zoneProximityBias ? " +near" : "");
                else
                    std::snprintf(targetMode, sizeof(targetMode), "%s", AimTargetModeName(config_.aim.targetMode));
                char settings[192]{};
                if (config_.aim.autoFire)
                    std::snprintf(settings, sizeof(settings), "FOV %.0f px | %s | Auto Fire %s, Assist %s", config_.aim.radiusPixels, targetMode,
                                  AutoClickModeName(config_.aim.autoClickMode), config_.aim.autoAimAssist ? "On" : "Off");
                else
                    std::snprintf(settings, sizeof(settings), "FOV %.0f px | %s | Auto Fire Off", config_.aim.radiusPixels, targetMode);
                const ImVec2 settingsSize = ImGui::CalcTextSize(settings);
                const ImVec2 settingsPos(origin.x + (size.x - settingsSize.x) * 0.5f, origin.y + 10.0f);
                draw->AddRectFilled(ImVec2(settingsPos.x - 8.0f, settingsPos.y - 4.0f), ImVec2(settingsPos.x + settingsSize.x + 8.0f, settingsPos.y + settingsSize.y + 4.0f),
                                    IM_COL32(8, 10, 11, 185), 5.0f);
                draw->AddText(settingsPos, IM_COL32(240, 240, 238, 235), settings);
            }
        }
        DrawNotice(*draw, origin, size);
        draw->PopClipRect();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    if (!open)
    {
        fuser_.Stop();
        fuserWindowHandle_ = nullptr;
    }
}

void MainWindow::SaveConfig()
{
    std::string error;
    configMessage_ = configStore_.Save(config_, error) ? "Configuration saved." : "Save failed: " + error;
}
