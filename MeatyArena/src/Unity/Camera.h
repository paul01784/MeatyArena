#pragma once

#include "../Memory/MemoryClient.h"
#include "ViewMatrix.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace Unity
{
    class Camera
    {
    public:
        explicit Camera(const MemoryClient& memory) : memory_(memory)
        {
        }
        bool Tick(std::string& error, std::uint64_t localPlayer = 0);
        void Invalidate()
        {
            address_ = 0;
            managerInstance_ = 0;
            managerInstanceSlot_ = 0;
            opticManagerInstance_ = 0;
            opticAddress_ = 0;
            ready_ = false;
            ads_ = false;
            usingOptic_ = false;
            magnification_ = 1.0f;
            opticStatus_ = "FPS camera; ADS inactive";
            holdingPreviousFrame_ = false;
            hasLastValidOpticSample_ = false;
            lastValidOpticAddress_ = 0;
            lastValidOpticSample_ = {};
            lastOpticPwa_ = 0;
            lastOpticsList_ = 0;
            lastOpticSight_ = 0;
            lastCurrentOpticSight_ = 0;
            nextManagerProbe_ = {};
        }
        bool WorldToScreen(const Vector3& world, Vector2& screen, float width, float height) const;
        bool Ready() const
        {
            return ready_;
        }
        std::uint64_t Address() const
        {
            return usingOptic_ ? opticAddress_ : address_;
        }
        std::uint64_t FpsAddress() const
        {
            return address_;
        }
        std::uint64_t OpticAddress() const
        {
            return opticAddress_;
        }
        bool Ads() const
        {
            return ads_;
        }
        bool UsingOptic() const
        {
            return usingOptic_;
        }
        float Magnification() const
        {
            return magnification_;
        }
        const std::string& OpticStatus() const
        {
            return opticStatus_;
        }
        float Fov() const
        {
            return fov_;
        }
        float Aspect() const
        {
            return aspect_;
        }
        Vector3 Position() const
        {
            return matrix_.GetWorldPosition();
        }
        std::uint64_t RejectedSamples() const
        {
            return rejectedSamples_;
        }
        std::uint64_t CameraSwitches() const
        {
            return cameraSwitches_;
        }
        bool HoldingPreviousFrame() const
        {
            return holdingPreviousFrame_;
        }

    private:
        bool Resolve(std::string& error);
        const MemoryClient& memory_;
        ViewMatrix matrix_;
        std::uint64_t address_ = 0;
        std::uint64_t managerInstance_ = 0;
        std::uint64_t managerInstanceSlot_ = 0;
        std::uint64_t opticManagerInstance_ = 0;
        std::uint64_t opticAddress_ = 0;
        float fov_ = 0.0f;
        float aspect_ = 0.0f;
        bool ready_ = false;
        bool ads_ = false;
        bool usingOptic_ = false;
        float magnification_ = 1.0f;
        std::string opticStatus_ = "FPS camera; ADS inactive";
        bool holdingPreviousFrame_ = false;
        Matrix4x4 lastValidOpticMatrix_{};
        float lastValidOpticFov_ = 0.0f;
        float lastValidOpticAspect_ = 0.0f;
        std::uint64_t lastValidOpticAddress_ = 0;
        std::uint64_t lastOpticPwa_ = 0;
        std::uint64_t lastOpticsList_ = 0;
        std::uint64_t lastOpticSight_ = 0;
        std::uint64_t lastCurrentOpticSight_ = 0;
        bool hasLastValidOpticSample_ = false;
        std::chrono::steady_clock::time_point lastValidOpticSample_{};
        std::chrono::steady_clock::time_point nextManagerProbe_{};
        std::uint64_t rejectedSamples_ = 0;
        std::uint64_t cameraSwitches_ = 0;
    };
} 
