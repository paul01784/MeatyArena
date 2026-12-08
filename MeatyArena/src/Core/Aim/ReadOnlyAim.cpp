#include "ReadOnlyAim.h"

#include "../InputDevice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace
{
    constexpr float AutoFireAcquireRadiusPixels = 6.0f;
    constexpr float MaximumAutoFireHoldBufferPixels = 40.0f;
    constexpr std::size_t AimZoneCount = 3;

    enum AimZone : std::size_t
    {
        HeadZone,
        CenterZone,
        LowerZone
    };

    std::size_t ZoneForBone(std::size_t boneIndex)
    {
        if (boneIndex <= 1)
            return HeadZone;
        if (boneIndex >= 12)
            return LowerZone;
        return CenterZone;
    }

    struct ZoneCandidate
    {
        Unity::Vector2 screen{};
        float distanceSquared = (std::numeric_limits<float>::max)();
        int boneIndex = -1;
        bool valid = false;
    };
} // namespace

void ReadOnlyAim::StopAutoFire()
{
    if (autoHolding_ && inputDevice.IsConnected() && !inputDevice.ButtonUp(InputMouseButton::Left))
        (void)inputDevice.ButtonForceRelease(InputMouseButton::Left);
    autoHolding_ = false;
    autoTriggered_ = false;
}

void ReadOnlyAim::ResetWeightedTarget()
{
    weightedTarget_ = 0;
    weightedBoneIndex_ = -1;
}

const char* ReadOnlyAim::StateText() const
{
    switch (state_)
    {
    case AimState::Disabled:
        return "Disabled";
    case AimState::CameraUnavailable:
        return "Camera unavailable";
    case AimState::FireportUnavailable:
        return "Fireport unavailable";
    case AimState::DeviceDisconnected:
        return "MAKCU / Ferrum disconnected";
    case AimState::DmaKeyboardUnavailable:
        return "DMA keyboard unavailable";
    case AimState::InvalidViewport:
        return "Invalid viewport size";
    case AimState::WaitingForActivation:
        return "Waiting for activation key";
    case AimState::NoValidTargets:
        return "No valid target bones";
    case AimState::OutsideRadius:
        return "Targets outside aim radius";
    case AimState::OnTarget:
        return "On target";
    case AimState::AutoFiring:
        return "Triggerbot active";
    case AimState::Moving:
        return "Sending movement";
    case AimState::MoveFailed:
        return "Device movement failed";
    case AimState::AutoFireFailed:
        return "Triggerbot failed";
    default:
        return "Unknown";
    }
}

void ReadOnlyAim::Tick(const AimConfig& config, const MemoryClient& memory, const Unity::Camera& camera, const std::vector<PlayerSnapshot>& players, std::uint64_t localPlayer,
                       float width, float height)
{
    lastTarget_ = 0;
    lastBoneIndex_ = -1;
    activationHeld_ = false;
    activationFromDma_ = false;
    projectedCandidates_ = 0;
    lastMoveX_ = 0;
    lastMoveY_ = 0;
    autoAligned_ = false;
    autoPressedThisTick_ = false;
    manualFireHeld_ = false;
    lastTargetDistancePixels_ = 0.0f;

    // Keep the fireport live independently of aim. Aim prefers it when it is
    // valid and falls back to screen centre without disabling target updates.
    if (camera.Ready() && width > 0.0f && height > 0.0f)
        fireport_.Update(memory, camera, localPlayer, width, height);
    else
        fireport_.Clear(camera.Ready() ? FireportState::ProjectionUnavailable : FireportState::Disabled);

    if (!config.enabled)
    {
        StopAutoFire();
        ResetWeightedTarget();
        state_ = AimState::Disabled;
        return;
    }
    if (!camera.Ready())
    {
        StopAutoFire();
        ResetWeightedTarget();
        state_ = AimState::CameraUnavailable;
        return;
    }
    if (width <= 0 || height <= 0)
    {
        StopAutoFire();
        ResetWeightedTarget();
        state_ = AimState::InvalidViewport;
        return;
    }
    Unity::Vector2 aimReference{width * 0.5f, height * 0.5f};
    if (fireport_.AimReferenceReady())
        aimReference = fireport_.AimReference();
    if (!inputDevice.IsConnected())
    {
        autoHolding_ = false;
        ResetWeightedTarget();
        state_ = AimState::DeviceDisconnected;
        return;
    }
    if (!memory.KeyboardReady())
    {
        StopAutoFire();
        ResetWeightedTarget();
        state_ = AimState::DmaKeyboardUnavailable;
        return;
    }
    activationFromDma_ = memory.IsKeyDown(static_cast<std::uint32_t>(config.activationKey));
    activationHeld_ = activationFromDma_;
    if (!activationHeld_)
    {
        StopAutoFire();
        ResetWeightedTarget();
        state_ = AimState::WaitingForActivation;
        return;
    }
    if (config.boneTargetMode != BoneTargetMode::WeightedZones)
        ResetWeightedTarget();
    const bool triggerbotEnabled = config.mode != AimMode::AimOnly;
    const bool aimMovementEnabled = config.mode != AimMode::TriggerbotOnly;
    Unity::Vector2 best{};
    const float holdBuffer = (std::clamp)(config.autoFireHoldBufferPixels, 0.0f, MaximumAutoFireHoldBufferPixels);
    const float autoFireReleaseRadius = AutoFireAcquireRadiusPixels + holdBuffer;
    const bool useAutoFireHoldBuffer = autoHolding_ && config.autoClickMode == AutoClickMode::Auto;
    const float targetSearchRadius = useAutoFireHoldBuffer ? (std::max)(config.radiusPixels, autoFireReleaseRadius) : config.radiusPixels;
    const float targetSearchRadiusSquared = targetSearchRadius * targetSearchRadius;
    const bool requiresFov = config.targetMode != AimTargetMode::Cqb;
    float bestDistance = (std::numeric_limits<float>::max)();
    float bestRank = (std::numeric_limits<float>::max)();
    int localTeam = -1;
    bool localPositionReady = false;
    Unity::Vector3 localPosition{};
    for (const auto& player : players)
        if (player.active && player.local)
        {
            if (player.teamId >= 0)
                localTeam = player.teamId;
            if (player.hasPosition)
            {
                localPosition = {player.x, player.y, player.z};
                localPositionReady = true;
            }
            break;
        }

    const std::array<double, AimZoneCount> configuredZoneWeights = {static_cast<double>((std::clamp)(config.headZonePercent, 0, 100)),
                                                                    static_cast<double>((std::clamp)(config.centerZonePercent, 0, 100)),
                                                                    static_cast<double>((std::clamp)(config.lowerZonePercent, 0, 100))};
    const bool anyZoneEnabled = configuredZoneWeights[HeadZone] > 0.0 || configuredZoneWeights[CenterZone] > 0.0 || configuredZoneWeights[LowerZone] > 0.0;
    const float proximityScale = requiresFov ? targetSearchRadius : std::hypot(width, height);

    for (const auto& player : players)
    {
        if (!player.active || player.local || (localTeam >= 0 && player.teamId == localTeam))
            continue;

        const auto project = [&](const Unity::Vector3& position, int boneIndex)
        {
            ZoneCandidate candidate{};
            Unity::Vector2 screen{};
            if (!camera.WorldToScreen(position, screen, width, height) || screen.x < 0.0f || screen.x > width || screen.y < 0.0f || screen.y > height)
                return candidate;
            ++projectedCandidates_;
            const float dx = screen.x - aimReference.x;
            const float dy = screen.y - aimReference.y;
            const float distanceSquared = dx * dx + dy * dy;
            if (requiresFov && distanceSquared >= targetSearchRadiusSquared)
                return candidate;
            candidate.screen = screen;
            candidate.distanceSquared = distanceSquared;
            candidate.boneIndex = boneIndex;
            candidate.valid = true;
            return candidate;
        };

        ZoneCandidate selected{};
        float playerScreenDistance = (std::numeric_limits<float>::max)();
        if (config.boneTargetMode == BoneTargetMode::ClosestBone)
        {
            for (std::size_t index = 0; index < player.bones.size(); ++index)
            {
                if (!player.bones[index].valid)
                    continue;
                const ZoneCandidate candidate = project(player.bones[index].position, static_cast<int>(index));
                if (candidate.valid && candidate.distanceSquared < selected.distanceSquared)
                    selected = candidate;
            }
            playerScreenDistance = selected.distanceSquared;
        }
        else if (config.boneTargetMode == BoneTargetMode::FixedBone)
        {
            const int index = (std::clamp)(config.targetBoneIndex, 0, static_cast<int>(player.bones.size()) - 1);
            if (player.bones[index].valid)
                selected = project(player.bones[index].position, index);
            else if (index == 0 && player.hasHead)
                selected = project({player.headX, player.headY, player.headZ}, 0);
            playerScreenDistance = selected.distanceSquared;
        }
        else
        {
            std::array<ZoneCandidate, AimZoneCount> zones{};
            ZoneCandidate locked{};
            for (std::size_t index = 0; index < player.bones.size(); ++index)
            {
                if (!player.bones[index].valid)
                    continue;
                const std::size_t zoneIndex = ZoneForBone(index);
                if (anyZoneEnabled && configuredZoneWeights[zoneIndex] <= 0.0)
                    continue;
                const ZoneCandidate candidate = project(player.bones[index].position, static_cast<int>(index));
                if (!candidate.valid)
                    continue;
                playerScreenDistance = (std::min)(playerScreenDistance, candidate.distanceSquared);
                if (!zones[zoneIndex].valid || candidate.distanceSquared < zones[zoneIndex].distanceSquared)
                    zones[zoneIndex] = candidate;
                if (player.id == weightedTarget_ && static_cast<int>(index) == weightedBoneIndex_)
                    locked = candidate;
            }

            if (player.id == weightedTarget_ && locked.valid)
                selected = locked;
            else
            {
                std::array<double, AimZoneCount> weights = configuredZoneWeights;
                if (!anyZoneEnabled)
                    weights.fill(1.0);
                double weightTotal = 0.0;
                for (std::size_t zone = 0; zone < AimZoneCount; ++zone)
                {
                    if (!zones[zone].valid)
                    {
                        weights[zone] = 0.0;
                        continue;
                    }
                    if (config.zoneProximityBias)
                    {
                        const float distanceRatio = (std::clamp)(std::sqrt(zones[zone].distanceSquared) / proximityScale, 0.0f, 1.0f);
                        weights[zone] *= 0.25 + 0.75 * (1.0 - distanceRatio);
                    }
                    weightTotal += weights[zone];
                }
                if (weightTotal > 0.0)
                {
                    std::discrete_distribution<std::size_t> distribution(weights.begin(), weights.end());
                    selected = zones[distribution(random_)];
                }
            }
        }

        if (!selected.valid)
            continue;

        float rank = playerScreenDistance;
        if (config.targetMode != AimTargetMode::Fov && localPositionReady && player.hasPosition)
        {
            const float dx = player.x - localPosition.x;
            const float dy = player.y - localPosition.y;
            const float dz = player.z - localPosition.z;
            rank = dx * dx + dy * dy + dz * dz;
        }
        if (rank >= bestRank)
            continue;

        bestRank = rank;
        best = selected.screen;
        bestDistance = selected.distanceSquared;
        lastTarget_ = player.id;
        lastBoneIndex_ = selected.boneIndex;
    }

    if (!lastTarget_)
    {
        StopAutoFire();
        if (config.boneTargetMode == BoneTargetMode::WeightedZones)
            ResetWeightedTarget();
        state_ = projectedCandidates_ == 0 || !requiresFov ? AimState::NoValidTargets : AimState::OutsideRadius;
        return;
    }
    if (config.boneTargetMode == BoneTargetMode::WeightedZones)
    {
        weightedTarget_ = lastTarget_;
        weightedBoneIndex_ = lastBoneIndex_;
    }
    lastTargetDistancePixels_ = std::sqrt(bestDistance);
    const float autoFireRadius = useAutoFireHoldBuffer ? autoFireReleaseRadius : AutoFireAcquireRadiusPixels;
    autoAligned_ = triggerbotEnabled && bestDistance <= autoFireRadius * autoFireRadius;
    if (autoAligned_)
    {
        if (config.autoClickMode == AutoClickMode::Single)
        {
            if (autoHolding_)
            {
                if (!inputDevice.ButtonUp(InputMouseButton::Left))
                    (void)inputDevice.ButtonForceRelease(InputMouseButton::Left);
                autoHolding_ = false;
                autoTriggered_ = false;
            }
            if (!autoTriggered_)
            {
                if (!inputDevice.ButtonDown(InputMouseButton::Left))
                {
                    state_ = AimState::AutoFireFailed;
                    return;
                }
                if (!inputDevice.ButtonUp(InputMouseButton::Left))
                {
                    (void)inputDevice.ButtonForceRelease(InputMouseButton::Left);
                    state_ = AimState::AutoFireFailed;
                    return;
                }
                autoPressedThisTick_ = true;
                autoTriggered_ = true;
                ++autoHoldCount_;
            }
        }
        else
        {
            autoTriggered_ = false;
            if (!autoHolding_)
            {
                manualFireHeld_ = memory.IsKeyDown(VK_LBUTTON);
                if (!manualFireHeld_)
                {
                    if (!inputDevice.ButtonDown(InputMouseButton::Left))
                    {
                        state_ = AimState::AutoFireFailed;
                        return;
                    }
                    autoPressedThisTick_ = true;
                    autoHolding_ = true;
                    ++autoHoldCount_;
                }
            }
        }
    }
    else
        StopAutoFire();
    if (!aimMovementEnabled)
    {
        state_ = autoHolding_ || manualFireHeld_ || autoPressedThisTick_ ? AimState::AutoFiring : AimState::OnTarget;
        return;
    }
    const float strength = (std::clamp)(config.strength, 0.01f, 1.0f);
    const int limit = (std::clamp)(config.maxStepPixels, 1, 100);
    lastMoveX_ = (std::clamp)(static_cast<int>(std::lround((best.x - aimReference.x) * strength * inputDevice.GetMouseUnitsPerScreenPixelX())), -limit, limit);
    lastMoveY_ = (std::clamp)(static_cast<int>(std::lround((best.y - aimReference.y) * strength * inputDevice.GetMouseUnitsPerScreenPixelY())), -limit, limit);
    if (!lastMoveX_ && !lastMoveY_)
    {
        state_ = autoHolding_ || manualFireHeld_ || autoPressedThisTick_ ? AimState::AutoFiring : AimState::OnTarget;
        return;
    }
    state_ = inputDevice.Move(lastMoveX_, lastMoveY_) ? AimState::Moving : AimState::MoveFailed;
}
