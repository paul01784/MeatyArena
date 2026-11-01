#include "Camera.h"

#include "../Core/Logging/Log.h"
#include "../SDK/Offsets.h"
#include "../SDK/TargetProfile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <sstream>

namespace
{
    float LengthSquared(const Unity::Vector3& value)
    {
        return value.x * value.x + value.y * value.y + value.z * value.z;
    }

    float Dot(const Unity::Vector3& left, const Unity::Vector3& right)
    {
        return left.x * right.x + left.y * right.y + left.z * right.z;
    }

    bool ValidViewMatrix(const Unity::Matrix4x4& matrix)
    {
        constexpr float kMaximumElement = 1000000.0f;
        for (const auto& row : matrix.m)
            for (const float value : row)
                if (!std::isfinite(value) || std::fabs(value) > kMaximumElement)
                    return false;

        const Unity::Vector3 right{matrix.m[0][0], matrix.m[1][0], matrix.m[2][0]};
        const Unity::Vector3 up{matrix.m[0][1], matrix.m[1][1], matrix.m[2][1]};
        const Unity::Vector3 forward{matrix.m[0][2], matrix.m[1][2], matrix.m[2][2]};
        const float rightLength = std::sqrt(LengthSquared(right));
        const float upLength = std::sqrt(LengthSquared(up));
        const float forwardLength = std::sqrt(LengthSquared(forward));
        if (rightLength < 0.5f || rightLength > 1.5f || upLength < 0.5f || upLength > 1.5f || forwardLength < 0.5f || forwardLength > 1.5f)
            return false;

        constexpr float kMaximumNormalizedDot = 0.2f;
        return std::fabs(matrix.m[0][3]) <= 0.001f && std::fabs(matrix.m[1][3]) <= 0.001f &&
               std::fabs(matrix.m[2][3]) <= 0.001f && std::fabs(matrix.m[3][3] - 1.0f) <= 0.001f &&
               std::fabs(Dot(right, up) / (rightLength * upLength)) < kMaximumNormalizedDot &&
               std::fabs(Dot(right, forward) / (rightLength * forwardLength)) < kMaximumNormalizedDot &&
               std::fabs(Dot(up, forward) / (upLength * forwardLength)) < kMaximumNormalizedDot;
    }

    float MagnifiedVerticalFov(const float fpsFov, const float magnification)
    {
        if (!std::isfinite(fpsFov) || fpsFov <= 1.0f || fpsFov >= 179.0f ||
            !std::isfinite(magnification) || magnification <= 0.0f)
            return 0.0f;

        constexpr float DegreesToHalfRadians = 0.008726646259971648f;
        constexpr float RadiansToDegrees = 57.29577951308232f;
        return 2.0f * std::atan(std::tan(fpsFov * DegreesToHalfRadians) / magnification) * RadiansToDegrees;
    }

    bool ReadViewMatrix(const MemoryClient& memory, std::uint64_t camera, Unity::Matrix4x4& matrix)
    {
        const auto configured = UnityOffsets::Camera::ViewMatrix;
        if (memory.TryRead(camera + configured, matrix, true) && ValidViewMatrix(matrix))
            return true;

        return configured != 0x80 && memory.TryRead(camera + 0x80, matrix, true) && ValidViewMatrix(matrix);
    }

    bool ValidCamera(const MemoryClient& memory, std::uint64_t camera)
    {
        Unity::Matrix4x4 matrix{};
        float fov = 0.0f;
        return Unity::IsValidAddress(camera) && ReadViewMatrix(memory, camera, matrix) &&
               memory.TryRead(camera + UnityOffsets::Camera::Fov, fov, true) && std::isfinite(fov) &&
               fov >= 1.0f && fov < 180.0f && ValidViewMatrix(matrix);
    }

    bool Pointer(const MemoryClient& memory, const std::uint64_t address, std::uint64_t& value)
    {
        return memory.TryRead(address, value, true) && Unity::IsValidAddress(value);
    }

    bool OpticOffsetsReady()
    {
        using namespace ArenaOffsets;
        return Player::ProceduralWeaponAnimation && ProceduralWeaponAnimation::IsAiming && ProceduralWeaponAnimation::Optics &&
               SightNBone::Mod && SightNBone::Bone && SightComponent::Template && SightComponent::ScopeSelectedModes &&
               SightComponent::SelectedScope && SightComponent::ScopeZoomValue && SightInterface::Zooms &&
               CameraManager::OpticCameraManager && OpticCameraManager::Camera && OpticCameraManager::CurrentOpticSight &&
               OpticSight::ScopeTransform;
    }

    bool SameUnityObject(const MemoryClient& memory, const std::uint64_t left, const std::uint64_t right)
    {
        if (!Unity::IsValidAddress(left) || !Unity::IsValidAddress(right))
            return false;
        if (left == right)
            return true;
        std::uint64_t leftNative = 0, rightNative = 0;
        return Pointer(memory, left + 0x10, leftNative) && Pointer(memory, right + 0x10, rightNative) && leftNative == rightNative;
    }

    float ReadSelectedZoom(const MemoryClient& memory, const std::uint64_t sightTemplate, const std::uint64_t selectedModes, const int selectedScope,
                           const float scopeZoomValue)
    {
        constexpr int MaximumScopes = 16;
        constexpr int MaximumModes = 16;
        if (!Unity::IsValidAddress(sightTemplate) || selectedScope < 0 || selectedScope >= MaximumScopes)
            return -1.0f;

        std::uint64_t zoomArrays = 0;
        if (!Pointer(memory, sightTemplate + ArenaOffsets::SightInterface::Zooms, zoomArrays))
            return -1.0f;
        int scopeCount = 0;
        if (!memory.TryRead(zoomArrays + 0x18, scopeCount, true) || scopeCount <= 0 || scopeCount > MaximumScopes || selectedScope >= scopeCount)
            return -1.0f;

        int selectedMode = 0;
        if (Unity::IsValidAddress(selectedModes))
        {
            int modeEntryCount = 0;
            if (memory.TryRead(selectedModes + 0x18, modeEntryCount, true) && modeEntryCount > 0 && modeEntryCount <= MaximumScopes && selectedScope < modeEntryCount)
                memory.TryRead(selectedModes + 0x20 + static_cast<std::uint64_t>(selectedScope) * sizeof(int), selectedMode, true);
        }

        std::uint64_t zoomArray = 0;
        if (!Pointer(memory, zoomArrays + 0x20 + static_cast<std::uint64_t>(selectedScope) * sizeof(std::uint64_t), zoomArray))
            return -1.0f;
        int zoomCount = 0;
        if (!memory.TryRead(zoomArray + 0x18, zoomCount, true) || zoomCount <= 0 || zoomCount > MaximumModes)
            return -1.0f;
        if (selectedMode < 0 || selectedMode >= zoomCount)
            selectedMode = 0;

        float selectedZoom = -1.0f;
        if (!memory.TryRead(zoomArray + 0x20 + static_cast<std::uint64_t>(selectedMode) * sizeof(float), selectedZoom, true) ||
            !std::isfinite(selectedZoom) || selectedZoom <= 0.0f || selectedZoom >= 100.0f)
            return -1.0f;

        float minimumZoom = 100.0f, maximumZoom = 0.0f;
        for (int scope = 0; scope < scopeCount; ++scope)
        {
            std::uint64_t modes = 0;
            int modeCount = 0;
            if (!Pointer(memory, zoomArrays + 0x20 + static_cast<std::uint64_t>(scope) * sizeof(std::uint64_t), modes) ||
                !memory.TryRead(modes + 0x18, modeCount, true) || modeCount <= 0 || modeCount > MaximumModes)
                continue;
            for (int mode = 0; mode < modeCount; ++mode)
            {
                float zoom = 0.0f;
                if (memory.TryRead(modes + 0x20 + static_cast<std::uint64_t>(mode) * sizeof(float), zoom, true) && std::isfinite(zoom) && zoom > 0.0f && zoom < 100.0f)
                {
                    minimumZoom = (std::min)(minimumZoom, zoom);
                    maximumZoom = (std::max)(maximumZoom, zoom);
                }
            }
        }

        // Arena exposes a live optic FOV for variable scopes. Its observed
        // 1x endpoint is roughly 26.5 degrees (EFT uses 30), so use Arena's
        // baseline before clamping to the template's declared zoom range.
        if (minimumZoom > 0.0f && maximumZoom > minimumZoom + 0.01f && std::isfinite(scopeZoomValue) && scopeZoomValue > 0.0f)
        {
            constexpr float ScopeBaseFov = 26.5f;
            constexpr float EndpointTolerance = 0.15f;
            const float liveZoom = ScopeBaseFov / scopeZoomValue;
            if (std::isfinite(liveZoom) && liveZoom >= minimumZoom - EndpointTolerance &&
                liveZoom <= maximumZoom * (1.0f + EndpointTolerance))
            {
                selectedZoom = (std::clamp)(liveZoom, minimumZoom, maximumZoom);

                // Honour the template's exact 1x stop despite small live-FOV
                // noise near the endpoint.
                if (minimumZoom <= 1.01f && selectedZoom <= 1.15f)
                    selectedZoom = minimumZoom;
            }
        }
        return selectedZoom;
    }

    bool ReadActiveMagnification(const MemoryClient& memory, const std::uint64_t pwa, const std::uint64_t currentOpticSight,
                                 const std::uint64_t currentScopeTransform, float& magnification, std::uint64_t& sightIdentity,
                                 std::uint64_t& opticsListIdentity)
    {
        constexpr int MaximumOptics = 16;
        magnification = 1.0f;
        sightIdentity = 0;
        opticsListIdentity = 0;
        std::uint64_t opticsList = 0, items = 0;
        int count = 0;
        if (!Pointer(memory, pwa + ArenaOffsets::ProceduralWeaponAnimation::Optics, opticsList) ||
            !memory.TryRead(opticsList + UnityOffsets::ManagedList::Count, count, true) || count <= 0 || count > MaximumOptics ||
            !Pointer(memory, opticsList + UnityOffsets::ManagedList::ItemsPtr, items))
            return false;
        opticsListIdentity = opticsList;

        float firstValidZoom = -1.0f;
        std::uint64_t firstValidSight = 0;
        int validSights = 0;
        for (int index = 0; index < count; ++index)
        {
            std::uint64_t sightBone = 0, sightComponent = 0, sightTemplate = 0, selectedModes = 0, boneTransform = 0;
            if (!Pointer(memory, items + UnityOffsets::ManagedArray::FirstElement + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), sightBone) ||
                !Pointer(memory, sightBone + ArenaOffsets::SightNBone::Mod, sightComponent) ||
                !Pointer(memory, sightComponent + ArenaOffsets::SightComponent::Template, sightTemplate))
                continue;

            Pointer(memory, sightBone + ArenaOffsets::SightNBone::Bone, boneTransform);
            Pointer(memory, sightComponent + ArenaOffsets::SightComponent::ScopeSelectedModes, selectedModes);
            int selectedScope = -1;
            float scopeZoomValue = 0.0f;
            memory.TryRead(sightComponent + ArenaOffsets::SightComponent::SelectedScope, selectedScope, true);
            memory.TryRead(sightComponent + ArenaOffsets::SightComponent::ScopeZoomValue, scopeZoomValue, true);
            const float zoom = ReadSelectedZoom(memory, sightTemplate, selectedModes, selectedScope, scopeZoomValue);
            if (!std::isfinite(zoom) || zoom <= 0.0f)
                continue;

            ++validSights;
            if (firstValidZoom < 0.0f)
            {
                firstValidZoom = zoom;
                firstValidSight = sightBone;
            }
            const bool selected = currentOpticSight == sightBone || currentOpticSight == sightComponent ||
                                  SameUnityObject(memory, currentScopeTransform, boneTransform);
            if (selected)
            {
                magnification = zoom;
                sightIdentity = sightBone;
                return true;
            }
        }

        // Match MeatyArena's selection policy: prefer CurrentOpticSight, then
        // retain the first valid sight when the managed/current-sight objects
        // cannot be compared (common when those wrapper fields are hidden).
        if (validSights > 0)
        {
            magnification = firstValidZoom;
            sightIdentity = firstValidSight;
            return true;
        }
        return false;
    }

    struct OpticSelection
    {
        std::uint64_t manager = 0;
        std::uint64_t camera = 0;
        float magnification = 1.0f;
        bool sightResolved = false;
        std::uint64_t opticsList = 0;
        std::uint64_t sight = 0;
        std::uint64_t currentSight = 0;
    };

    bool ResolveOpticSelection(const MemoryClient& memory, const std::uint64_t cameraManager, const std::uint64_t pwa, OpticSelection& selection)
    {
        selection = {};
        if (!OpticOffsetsReady() || !Unity::IsValidAddress(cameraManager) || !Unity::IsValidAddress(pwa) ||
            !Pointer(memory, cameraManager + ArenaOffsets::CameraManager::OpticCameraManager, selection.manager))
            return false;

        std::uint64_t currentSight = 0, currentScopeTransform = 0;
        if (memory.TryRead(selection.manager + ArenaOffsets::OpticCameraManager::CurrentOpticSight, currentSight, true) && Unity::IsValidAddress(currentSight))
            Pointer(memory, currentSight + ArenaOffsets::OpticSight::ScopeTransform, currentScopeTransform);
        else
            currentSight = 0;
        selection.currentSight = currentSight;

        if (!ReadActiveMagnification(memory, pwa, currentSight, currentScopeTransform, selection.magnification, selection.sight, selection.opticsList))
            return false;
        selection.sightResolved = true;

        std::uint64_t cameraReference = 0;
        return Pointer(memory, selection.manager + ArenaOffsets::OpticCameraManager::Camera, cameraReference) &&
               Pointer(memory, cameraReference + 0x10, selection.camera);
    }

    bool NativeCameraAddressFromInstance(const MemoryClient& memory, std::uint64_t instance, std::uint64_t& camera)
    {
        camera = 0;
        std::uint64_t cameraReference = 0;
        return Unity::IsValidAddress(instance) && memory.TryRead(instance + ArenaOffsets::CameraManager::Camera, cameraReference, true) && Unity::IsValidAddress(cameraReference) &&
               memory.TryRead(cameraReference + 0x10, camera, true) && Unity::IsValidAddress(camera);
    }

    bool NativeCameraFromInstance(const MemoryClient& memory, std::uint64_t instance, std::uint64_t& camera)
    {
        return NativeCameraAddressFromInstance(memory, instance, camera) && ValidCamera(memory, camera);
    }

    bool StaticInstance(const MemoryClient& memory, std::uint64_t klass, std::uint32_t staticFieldsOffset, std::uint64_t& instance, std::uint64_t& instanceSlot)
    {
        instance = 0;
        instanceSlot = 0;
        std::uint64_t staticFields = 0;
        if (!memory.TryRead(klass + staticFieldsOffset, staticFields, true) || !Unity::IsValidAddress(staticFields) || !memory.TryRead(staticFields, instance, true) ||
            !Unity::IsValidAddress(instance))
            return false;
        instanceSlot = staticFields;
        return true;
    }

    bool ResolveViaCameraManager(const MemoryClient& memory, std::uint64_t& camera, std::uint64_t& managerInstance, std::uint64_t& instanceSlot)
    {
        camera = 0;
        managerInstance = 0;
        instanceSlot = 0;
        if (Unity::IsValidAddress(ArenaOffsets::CameraManager::ClassAddress))
        {
            constexpr std::array<std::int32_t, 6> adjustments = {0, -0x10, -0x08, 0x08, 0x10, 0x18};
            for (const auto adjustment : adjustments)
            {
                const auto offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(ArenaOffsets::Il2CppClass::StaticFields) + adjustment);
                std::uint64_t instance = 0;
                std::uint64_t slot = 0;
                if (StaticInstance(memory, ArenaOffsets::CameraManager::ClassAddress, offset, instance, slot) && NativeCameraFromInstance(memory, instance, camera))
                {
                    managerInstance = instance;
                    instanceSlot = slot;
                    return true;
                }
            }
        }

        std::uint64_t gameAssembly = 0;
        if (!memory.ModuleBase(TargetProfile::GameAssemblyModule, gameAssembly) || !ArenaOffsets::CameraManager::GetInstanceRva)
            return false;
        const auto method = gameAssembly + ArenaOffsets::CameraManager::GetInstanceRva;
        std::array<std::uint8_t, 128> bytes{};
        if (!memory.Read(method, bytes.data(), bytes.size(), true))
            return false;

        // get_Instance normally loads the Il2CppClass through a RIP-relative
        for (std::size_t i = 0; i + 7 <= bytes.size(); ++i)
        {
            if (bytes[i] != 0x48 || bytes[i + 1] != 0x8D || bytes[i + 2] != 0x0D)
                continue;
            std::int32_t displacement = 0;
            std::memcpy(&displacement, bytes.data() + i + 3, sizeof(displacement));
            const auto classGlobal = static_cast<std::uint64_t>(static_cast<std::int64_t>(method + i + 7) + displacement);
            std::uint64_t klass = 0;
            if (!memory.TryRead(classGlobal, klass, true) || !Unity::IsValidAddress(klass))
                continue;
            constexpr std::array<std::int32_t, 6> adjustments = {0, -0x10, -0x08, 0x08, 0x10, 0x18};
            for (const auto adjustment : adjustments)
            {
                const auto offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(ArenaOffsets::Il2CppClass::StaticFields) + adjustment);
                std::uint64_t instance = 0;
                std::uint64_t slot = 0;
                if (StaticInstance(memory, klass, offset, instance, slot) && NativeCameraFromInstance(memory, instance, camera))
                {
                    managerInstance = instance;
                    instanceSlot = slot;
                    return true;
                }
            }
        }

        // Some builds load the singleton directly with mov rax,[rip+rel32]
        for (std::size_t i = 24; i + 7 <= bytes.size(); ++i)
        {
            if (bytes[i] != 0x48 || bytes[i + 1] != 0x8B || bytes[i + 2] != 0x05)
                continue;
            std::int32_t displacement = 0;
            std::memcpy(&displacement, bytes.data() + i + 3, sizeof(displacement));
            const auto global = static_cast<std::uint64_t>(static_cast<std::int64_t>(method + i + 7) + displacement);
            std::uint64_t instance = 0;
            if (memory.TryRead(global, instance, true) && NativeCameraFromInstance(memory, instance, camera))
            {
                managerInstance = instance;
                instanceSlot = global;
                return true;
            }
        }
        return false;
    }

    bool IsFpsCameraName(const MemoryClient& memory, std::uint64_t address)
    {
        if (!Unity::IsValidAddress(address))
            return false;
        char name[64]{};
        if (!memory.Read(address, name, sizeof(name), true))
            return false;
        name[sizeof(name) - 1] = '\0';
        return std::strstr(name, "FPS") && std::strstr(name, "Camera");
    }

    bool TryNamedCamera(const MemoryClient& memory, std::uint64_t camera, std::uint32_t objectOffset, std::uint32_t nameOffset)
    {
        std::uint64_t gameObject = 0, name = 0;
        return memory.TryRead(camera + objectOffset, gameObject, true) && Unity::IsValidAddress(gameObject) && memory.TryRead(gameObject + nameOffset, name, true) &&
               IsFpsCameraName(memory, name) && ValidCamera(memory, camera);
    }

    bool DiscoverNamedCameraLayout(const MemoryClient& memory, std::uint64_t camera, std::uint32_t& objectOffset, std::uint32_t& nameOffset)
    {
        constexpr std::size_t PointerCount = 0x100 / sizeof(std::uint64_t);
        std::array<std::uint64_t, PointerCount> cameraFields{};
        if (!memory.Read(camera, cameraFields.data(), sizeof(cameraFields), true))
            return false;
        for (std::size_t objectIndex = 2; objectIndex < cameraFields.size(); ++objectIndex)
        {
            const auto gameObject = cameraFields[objectIndex];
            if (!Unity::IsValidAddress(gameObject) || gameObject == camera)
                continue;
            std::array<std::uint64_t, PointerCount> objectFields{};
            if (!memory.Read(gameObject, objectFields.data(), sizeof(objectFields), true))
                continue;
            for (std::size_t nameIndex = 2; nameIndex < objectFields.size(); ++nameIndex)
            {
                if (!IsFpsCameraName(memory, objectFields[nameIndex]) || !ValidCamera(memory, camera))
                    continue;
                objectOffset = static_cast<std::uint32_t>(objectIndex * sizeof(std::uint64_t));
                nameOffset = static_cast<std::uint32_t>(nameIndex * sizeof(std::uint64_t));
                return true;
            }
        }
        return false;
    }
}

bool Unity::Camera::Resolve(std::string& error)
{
    std::uint64_t camera = 0;
    std::uint64_t managerInstance = 0;
    std::uint64_t instanceSlot = 0;
    if (ResolveViaCameraManager(memory_, camera, managerInstance, instanceSlot))
    {
        address_ = camera;
        managerInstance_ = managerInstance;
        managerInstanceSlot_ = instanceSlot;
        return true;
    }
    std::uint64_t unityBase = 0, allCameras = 0, items = 0;
    std::int32_t count = 0;
    if (!memory_.ModuleBase(TargetProfile::UnityPlayerModule, unityBase) || !memory_.TryRead(unityBase + UnityOffsets::AllCamerasRva, allCameras) || !IsValidAddress(allCameras) ||
        !memory_.TryRead(allCameras, items) || !IsValidAddress(items) || !memory_.TryRead(allCameras + 0x8, count) || count < 1 || count > 1024)
    {
        error = "Unity AllCameras list is unavailable.";
        return false;
    }
    for (int i = 0; i < (std::min)(count, 100); ++i)
    {
        std::uint64_t cameraCandidate = 0;
        if (!memory_.TryRead(items + static_cast<std::uint64_t>(i) * 8, cameraCandidate) || !IsValidAddress(cameraCandidate))
            continue;
        if (UnityOffsets::GoObjectClass != 0 && UnityOffsets::GoName != 0 && TryNamedCamera(memory_, cameraCandidate, UnityOffsets::GoObjectClass, UnityOffsets::GoName))
        {
            address_ = cameraCandidate;
            managerInstance_ = 0;
            managerInstanceSlot_ = 0;
            return true;
        }
        std::uint32_t objectOffset = 0, nameOffset = 0;
        if (!DiscoverNamedCameraLayout(memory_, cameraCandidate, objectOffset, nameOffset))
            continue;
        UnityOffsets::GoObjectClass = objectOffset;
        UnityOffsets::GoName = nameOffset;
        std::ostringstream message;
        message << "Camera: discovered AllCameras name layout object=0x" << std::hex << std::uppercase << objectOffset << ", name=0x" << nameOffset << ".";
        Log::Write(message.str());
        address_ = cameraCandidate;
        managerInstance_ = 0;
        managerInstanceSlot_ = 0;
        return true;
    }
    std::ostringstream detail;
    detail << "CameraManager.Instance unresolved (class=0x" << std::hex << ArenaOffsets::CameraManager::ClassAddress << ", get_Instance RVA=0x"
           << ArenaOffsets::CameraManager::GetInstanceRva << "); FPS Camera not found in AllCameras.";
    error = detail.str();
    return false;
}

bool Unity::Camera::Tick(std::string& error, const std::uint64_t localPlayer)
{
    const std::string previousOpticStatus = opticStatus_;
    ready_ = false;
    ads_ = false;
    usingOptic_ = false;
    magnification_ = 1.0f;
    opticManagerInstance_ = 0;
    opticAddress_ = 0;
    opticStatus_ = "FPS camera; ADS inactive";
    holdingPreviousFrame_ = false;
    const auto now = std::chrono::steady_clock::now();

    // CameraManager swaps its active native camera during death, spectating and respawn
    if (IsValidAddress(managerInstanceSlot_))
    {
        std::uint64_t currentManager = 0;
        if (memory_.TryRead(managerInstanceSlot_, currentManager, true) && IsValidAddress(currentManager))
            managerInstance_ = currentManager;
        else
        {
            managerInstance_ = 0;
            managerInstanceSlot_ = 0;
            address_ = 0;
        }
    }
    if (IsValidAddress(managerInstance_))
    {
        std::uint64_t currentCamera = 0;
        if (NativeCameraAddressFromInstance(memory_, managerInstance_, currentCamera))
        {
            if (IsValidAddress(address_) && currentCamera != address_)
            {
                ++cameraSwitches_;
                std::ostringstream message;
                message << "Camera: active address changed from 0x" << std::hex << address_ << " to 0x" << currentCamera << ".";
                Log::Write(message.str());
            }
            address_ = currentCamera;
        }
        else
        {
            managerInstance_ = 0;
            managerInstanceSlot_ = 0;
            address_ = 0;
        }
    }

    // A camera destroyed during death can remain readable with a plausible matrix
    if (now >= nextManagerProbe_)
    {
        nextManagerProbe_ = now + std::chrono::milliseconds(50);
        std::uint64_t probedCamera = 0;
        std::uint64_t probedManager = 0;
        std::uint64_t probedSlot = 0;
        if (ResolveViaCameraManager(memory_, probedCamera, probedManager, probedSlot))
        {
            if (IsValidAddress(address_) && probedCamera != address_)
            {
                ++cameraSwitches_;
                std::ostringstream message;
                message << "Camera: periodic validation changed address from 0x" << std::hex << address_ << " to 0x" << probedCamera << ".";
                Log::Write(message.str());
            }
            address_ = probedCamera;
            managerInstance_ = probedManager;
            managerInstanceSlot_ = probedSlot;
        }
    }
    if (!IsValidAddress(address_) && !Resolve(error))
        return false;

    // The FPS camera is the mandatory baseline. Optic selection below may
    // replace this sample, but no optic failure can make a valid FPS sample
    // unavailable.
    Matrix4x4 raw{};
    float sampledFov = 0.0f;
    float sampledAspect = 0.0f;
    memory_.TryRead(address_ + UnityOffsets::Camera::AspectRatio, sampledAspect, true);
    if (!std::isfinite(sampledAspect) || sampledAspect <= 0.0f)
        sampledAspect = 0.0f;
    if (!ReadViewMatrix(memory_, address_, raw) || !memory_.TryRead(address_ + UnityOffsets::Camera::Fov, sampledFov, true) ||
        !std::isfinite(sampledFov) || sampledFov < 1.0f || sampledFov >= 180.0f || !ValidViewMatrix(raw))
    {
        ++rejectedSamples_;
        address_ = 0;
        error = "Camera matrix or FOV read failed validation; resolving the active camera again.";
        return false;
    }
    matrix_.Update(raw);
    fov_ = sampledFov;
    aspect_ = sampledAspect;

    std::uint64_t pwa = 0;
    if (IsValidAddress(localPlayer) && ArenaOffsets::Player::ProceduralWeaponAnimation && ArenaOffsets::ProceduralWeaponAnimation::IsAiming &&
        Pointer(memory_, localPlayer + ArenaOffsets::Player::ProceduralWeaponAnimation, pwa))
        memory_.TryRead(pwa + ArenaOffsets::ProceduralWeaponAnimation::IsAiming, ads_, true);

    if (ads_)
    {
        constexpr auto OpticSampleGrace = std::chrono::milliseconds(100);
        OpticSelection optic{};
        const bool opticReady = ResolveOpticSelection(memory_, managerInstance_, pwa, optic);
        if (optic.sightResolved)
        {
            const bool sightChanged = pwa != lastOpticPwa_ || optic.opticsList != lastOpticsList_ || optic.sight != lastOpticSight_ ||
                                      optic.currentSight != lastCurrentOpticSight_;
            if (sightChanged)
            {
                hasLastValidOpticSample_ = false;
                lastValidOpticAddress_ = 0;
                lastValidOpticSample_ = {};
            }
            lastOpticPwa_ = pwa;
            lastOpticsList_ = optic.opticsList;
            lastOpticSight_ = optic.sight;
            lastCurrentOpticSight_ = optic.currentSight;
            magnification_ = optic.magnification;
        }
        if (!optic.sightResolved)
            opticStatus_ = "ADS active; sight zoom unresolved (FPS fallback)";
        else if (optic.magnification <= 1.01f)
            opticStatus_ = "ADS active; selected sight is 1x (FPS fallback)";
        else if (!opticReady)
            opticStatus_ = "ADS active; optic camera unavailable (FPS fallback)";
        else
        {
            Matrix4x4 opticRaw{};
            const float opticFov = MagnifiedVerticalFov(sampledFov, optic.magnification);
            const float opticAspect = sampledAspect;
            if (ReadViewMatrix(memory_, optic.camera, opticRaw) && opticFov > 1.0f && opticFov < 179.0f && ValidViewMatrix(opticRaw))
            {
                matrix_.Update(opticRaw);
                fov_ = opticFov;
                aspect_ = opticAspect;
                opticManagerInstance_ = optic.manager;
                opticAddress_ = optic.camera;
                magnification_ = optic.magnification;
                usingOptic_ = true;
                opticStatus_ = "ADS active; magnified optic camera selected";

                lastValidOpticMatrix_ = opticRaw;
                lastValidOpticFov_ = opticFov;
                lastValidOpticAspect_ = opticAspect;
                lastValidOpticAddress_ = optic.camera;
                hasLastValidOpticSample_ = true;
                lastValidOpticSample_ = now;
            }
            else if (hasLastValidOpticSample_ && optic.camera == lastValidOpticAddress_ && now - lastValidOpticSample_ <= OpticSampleGrace)
            {
                matrix_.Update(lastValidOpticMatrix_);
                fov_ = lastValidOpticFov_;
                aspect_ = lastValidOpticAspect_;
                opticManagerInstance_ = optic.manager;
                opticAddress_ = lastValidOpticAddress_;
                usingOptic_ = true;
                holdingPreviousFrame_ = true;
                opticStatus_ = "ADS active; magnified optic camera selected";
            }
            else
                opticStatus_ = "ADS active; optic sample invalid (FPS fallback)";
        }

        if (optic.sightResolved && optic.magnification > 1.01f && !opticReady && hasLastValidOpticSample_ &&
            now - lastValidOpticSample_ <= OpticSampleGrace)
        {
            matrix_.Update(lastValidOpticMatrix_);
            fov_ = lastValidOpticFov_;
            aspect_ = lastValidOpticAspect_;
            opticManagerInstance_ = optic.manager;
            opticAddress_ = lastValidOpticAddress_;
            usingOptic_ = true;
            holdingPreviousFrame_ = true;
            opticStatus_ = "ADS active; magnified optic camera selected";
        }
    }
    else
    {
        hasLastValidOpticSample_ = false;
        lastValidOpticAddress_ = 0;
        lastValidOpticSample_ = {};
        lastOpticPwa_ = 0;
        lastOpticsList_ = 0;
        lastOpticSight_ = 0;
        lastCurrentOpticSight_ = 0;
    }
    if (opticStatus_ != previousOpticStatus)
        Log::Write("Camera optic: " + opticStatus_ + ".");
    ready_ = true;
    error.clear();
    return true;
}

bool Unity::Camera::WorldToScreen(const Vector3& world, Vector2& screen, float width, float height) const
{
    const float viewportAspect = height > 0.0f ? width / height : 0.0f;
    return ready_ && matrix_.WorldToScreen(world, screen, width, height, fov_, viewportAspect);
}
