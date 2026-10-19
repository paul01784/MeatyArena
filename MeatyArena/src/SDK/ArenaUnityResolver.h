#pragma once

#include <cstdint>
#include <string>

class MemoryClient;

struct ArenaUnityLayout
{
    std::string version;

    std::uint32_t gameObjectManagerRva = 0;
    std::uint32_t gameObjectManagerLastActiveNode = 0;
    std::uint32_t gameObjectManagerActiveNodes = 0;

    std::uint32_t linkedListPrevious = 0;
    std::uint32_t linkedListNext = 0;
    std::uint32_t linkedListThisObject = 0;

    std::uint32_t gameObjectObjectClass = 0;
    std::uint32_t gameObjectComponents = 0;
    std::uint32_t gameObjectName = 0;

    std::uint32_t componentObjectClass = 0;
    std::uint32_t componentGameObject = 0;
    std::uint32_t componentArraySize = 0;
    std::uint32_t componentArrayCapacity = 0;
    std::uint32_t componentArrayEntryComponent = 0;
    std::uint32_t componentArrayEntryStride = 0;

    std::uint32_t managedNativePointer = 0;
    std::uint32_t objectClassTransformInternal = 0;
    std::uint32_t transformAccessHierarchy = 0;
    std::uint32_t transformAccessIndex = 0;
    std::uint32_t transformHierarchyVertices = 0;
    std::uint32_t transformHierarchyIndices = 0;
    std::uint32_t transformHierarchyWorldPosition = 0;
    std::uint32_t transformHierarchyWorldRotation = 0;
};

namespace ArenaUnityResolver
{
    bool Resolve(const MemoryClient& memory, ArenaUnityLayout& result, std::string& error);
}
