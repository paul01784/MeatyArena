#include "ArenaUnityResolver.h"

#include "Offsets.h"
#include "TargetProfile.h"
#include "../Memory/MemoryClient.h"
#include "../Unity/Bones.h"
#include "../Unity/Types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr std::size_t MinimumEvidence = 3;
    constexpr std::size_t MaximumGameObjects = 128;
    constexpr std::size_t MaximumComponents = 1024;

    struct NativeTrsX
    {
        Unity::Vector3 translation;
        std::uint32_t translationPadding = 0;
        Unity::Quaternion rotation;
        Unity::Vector3 scale;
        std::uint32_t scalePadding = 0;
    };
    static_assert(sizeof(NativeTrsX) == 0x30);

    bool Pointer(const MemoryClient& memory, std::uint64_t address, std::uint64_t& value)
    {
        return memory.TryRead(address, value, true) && Unity::IsValidAddress(value);
    }

    std::string ReadPrintableString(const MemoryClient& memory, std::uint64_t address, std::size_t maximum = 64)
    {
        if (!Unity::IsValidAddress(address) || maximum < 2)
            return {};
        std::array<char, 129> bytes{};
        const auto length = (std::min)(maximum, bytes.size() - 1);
        if (!memory.Read(address, bytes.data(), length, true))
            return {};
        std::size_t end = 0;
        while (end < length && bytes[end] >= 0x20 && bytes[end] < 0x7F)
            ++end;
        if (end < 3 || end == length || bytes[end] != '\0')
            return {};
        return std::string(bytes.data(), end);
    }

    bool IsIdentifier(const std::string& value)
    {
        if (value.size() < 3 || value.size() > 64)
            return false;
        return std::all_of(value.begin(), value.end(), [](const unsigned char character)
        {
            return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
                   (character >= '0' && character <= '9') || character == '_' || character == '<' ||
                   character == '>' || character == '`';
        });
    }

    std::string ReadClassName(const MemoryClient& memory, std::uint64_t objectClass)
    {
        std::uint64_t klass = 0, name = 0;
        if (!Pointer(memory, objectClass, klass) || !Pointer(memory, klass + 0x10, name))
            return {};
        const auto value = ReadPrintableString(memory, name);
        return IsIdentifier(value) ? value : std::string{};
    }

    bool HasReadablePointer(const MemoryClient& memory, std::uint64_t address)
    {
        for (std::uint32_t offset = 0; offset < 0x40; offset += 8)
        {
            std::uint64_t value = 0;
            if (Pointer(memory, address + offset, value))
                return true;
        }
        return false;
    }

    bool HasPlausibleGameObjectName(const MemoryClient& memory, std::uint64_t object)
    {
        for (std::uint32_t offset = 0x20; offset <= 0x120; offset += 8)
        {
            std::uint64_t pointer = 0;
            if (Pointer(memory, object + offset, pointer) && !ReadPrintableString(memory, pointer).empty())
                return true;
        }
        return false;
    }

    bool LooksLikeGameObject(const MemoryClient& memory, std::uint64_t object)
    {
        if (!Unity::IsValidAddress(object))
            return false;
        for (std::uint32_t offset = 0; offset <= 0x100; offset += 8)
        {
            std::uint64_t objectClass = 0;
            if (!Pointer(memory, object + offset, objectClass))
                continue;
            if (ReadClassName(memory, objectClass) == "GameObject")
                return true;
        }
        return HasPlausibleGameObjectName(memory, object);
    }

    std::string ReadUnityVersion(const MemoryClient& memory, std::uint64_t base, std::uint64_t size)
    {
        constexpr std::size_t ChunkSize = 64u * 1024u;
        constexpr std::size_t Overlap = 64;
        std::string bestVersion;
        unsigned bestMajor = 0;
        for (std::uint64_t offset = 0; offset < size; offset += ChunkSize)
        {
            const auto count = static_cast<std::size_t>((std::min<std::uint64_t>)(ChunkSize + Overlap, size - offset));
            std::vector<std::uint8_t> bytes(count);
            if (!memory.Read(base + offset, bytes.data(), bytes.size(), true))
                continue;
            for (std::size_t start = 0; start + 8 < bytes.size(); ++start)
            {
                std::size_t cursor = start;
                const auto digits = [&](const std::size_t minimum, const std::size_t maximum)
                {
                    const auto begin = cursor;
                    while (cursor < bytes.size() && bytes[cursor] >= '0' && bytes[cursor] <= '9')
                        ++cursor;
                    const auto length = cursor - begin;
                    return length >= minimum && length <= maximum;
                };
                if (!digits(1, 4) || cursor >= bytes.size() || bytes[cursor++] != '.' ||
                    !digits(1, 2) || cursor >= bytes.size() || bytes[cursor++] != '.' ||
                    !digits(1, 3) || cursor >= bytes.size())
                    continue;
                const auto tag = bytes[cursor++];
                if (tag != 'a' && tag != 'b' && tag != 'f' && tag != 'p' && tag != 'x')
                    continue;
                if (!digits(1, 3))
                    continue;
                unsigned major = 0;
                for (std::size_t index = start; index < bytes.size() && bytes[index] != '.'; ++index)
                    major = major * 10u + static_cast<unsigned>(bytes[index] - '0');
                if (!((major >= 4 && major <= 2023) || (major >= 6000 && major <= 6999)))
                    continue;

                if (major > bestMajor)
                {
                    bestMajor = major;
                    bestVersion.assign(reinterpret_cast<const char*>(bytes.data() + start), cursor - start);
                }
                if (major >= 6000)
                    return bestVersion;
            }
        }
        return bestVersion;
    }

    std::uint64_t DecodeRipRelative(const MemoryClient& memory, std::uint64_t instruction, std::uint32_t displacementOffset,
                                    std::uint32_t instructionLength, std::uint64_t moduleBase, std::uint64_t moduleSize)
    {
        std::int32_t displacement = 0;
        if (!memory.TryRead(instruction + displacementOffset, displacement, true))
            return 0;
        const auto target = static_cast<std::uint64_t>(static_cast<std::int64_t>(instruction + instructionLength) + displacement);
        return target >= moduleBase && target - moduleBase < moduleSize ? target : 0;
    }

    struct GomValidation
    {
        std::uint64_t instance = 0;
        std::uint64_t lastNode = 0;
        std::uint64_t activeNode = 0;
        std::uint32_t lastOffset = 0;
        std::uint32_t activeOffset = 0;
        std::size_t liveNodes = 0;
    };

    std::optional<GomValidation> ValidateGom(const MemoryClient& memory, std::uint64_t global)
    {
        std::uint64_t instance = 0;
        if (!Pointer(memory, global, instance))
            return std::nullopt;
        constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 3> layouts = {{{0x18, 0x20}, {0x20, 0x28}, {0x28, 0x30}}};
        std::optional<GomValidation> best;
        for (const auto& [lastOffset, activeOffset] : layouts)
        {
            std::uint64_t last = 0, active = 0;
            if (!Pointer(memory, instance + lastOffset, last) || !Pointer(memory, instance + activeOffset, active))
                continue;

            std::uint64_t firstObject = 0, lastObject = 0;
            if (!Pointer(memory, active + 0x10, firstObject) || !Pointer(memory, last + 0x10, lastObject))
                continue;

            std::size_t liveNodes = 0;
            std::unordered_set<std::uint64_t> visited;
            auto node = active;
            for (std::size_t index = 0; index < 32 && Unity::IsValidAddress(node) && visited.insert(node).second; ++index)
            {
                std::uint64_t object = 0;
                if (!Pointer(memory, node + 0x10, object))
                    break;
                ++liveNodes;
                std::uint64_t next = 0;
                if (!Pointer(memory, node + 0x08, next) || next == node)
                    break;
                node = next;
            }
            if (liveNodes && (!best || liveNodes > best->liveNodes))
                best = GomValidation{instance, last, active, lastOffset, activeOffset, liveNodes};
        }
        return best;
    }

    struct GomResult
    {
        std::uint32_t rva = 0;
        GomValidation validation;
    };

    std::optional<GomResult> ResolveGameObjectManager(const MemoryClient& memory, std::uint64_t base, std::uint64_t size)
    {
        struct Pattern { const char* bytes; bool broad; };
        constexpr Pattern patterns[] = {
            {"48 8B 0D ? ? ? ? 8B 41 ? 48 83 C0 ? ? ? ? ? ? ? ? 83 79", false},
            {"48 89 05 ? ? ? ? 48 83 C4 ? C3 33 C9", false},
            {"48 89 2D ? ? ? ? 48 8B 6C 24 ? 48 83 C4 ? 5E C3 33 ED", false},
            {"48 8B 35 ? ? ? ? 48 85 F6 0F 84 ? ? ? ? 8B 46", false},
            {"48 8B 15 ? ? ? ? 48 83 C2 ? 48 3B DA", false},
            {"48 8B 0D ? ? ? ? 4C 8D 4C 24 ? 4C 8D 44 24 ? 89 44 24", false},
            {"48 89 05 ? ? ? ? 48 83 C4", true},
            {"48 89 05 ? ? ? ? 48 83 C8", true},
        };
        constexpr const char* callSites[] = {
            "E8 ? ? ? ? 4C 8D 45 ? 89 5D ? 48 8D 55",
            "E8 ? ? ? ? 8B 48 ? ? ? ? ? ? ? ? 48 8D 77",
            "E8 ? ? ? ? 48 8B 58 ? 48 8D 78 ? 48 3B DF 74 ? ? ? ? 48 8B 53",
            "E8 ? ? ? ? 8B 48 ? ? ? ? ? ? ? ? 48 8D 6F",
            "E8 ? ? ? ? 48 8B 58 ? 48 8D 78 ? 48 3B DF 74 ? 66 66 66 0F 1F 84 00",
            "E8 ? ? ? ? 4C 8D 44 24 ? C7 44 24 ? ? ? ? ? 48 8D 54 24 ? 48 8B C8",
            "E8 ? ? ? ? 4C 8D 44 24 ? 89 5C 24 ? 48 8D 54 24",
        };
        struct Candidate
        {
            unsigned families = 0;
            bool fallback = false;
            std::optional<GomValidation> validation;
        };
        std::map<std::uint32_t, Candidate> candidates;
        for (const auto& pattern : patterns)
        {
            std::unordered_set<std::uint32_t> family;
            for (const auto match : memory.FindSignatures(TargetProfile::UnityPlayerModule, pattern.bytes, pattern.broad ? 256 : 64))
            {
                const auto global = DecodeRipRelative(memory, match, 3, 7, base, size);
                if (!global)
                    continue;
                const auto rva = static_cast<std::uint32_t>(global - base);
                auto validation = ValidateGom(memory, global);
                if (pattern.broad && !validation)
                    continue;
                auto& candidate = candidates[rva];
                candidate.validation = std::move(validation);
                if (family.insert(rva).second)
                    ++candidate.families;
            }
        }
        for (const auto callSite : callSites)
        {
            std::unordered_set<std::uint32_t> family;
            for (const auto match : memory.FindSignatures(TargetProfile::UnityPlayerModule, callSite, 64))
            {
                const auto getter = DecodeRipRelative(memory, match, 1, 5, base, size);
                if (!getter)
                    continue;
                std::array<std::uint8_t, 7> header{};
                if (!memory.Read(getter, header.data(), header.size(), true) || header[0] != 0x48 || header[1] != 0x8B || header[2] != 0x05)
                    continue;
                const auto global = DecodeRipRelative(memory, getter, 3, 7, base, size);
                if (!global)
                    continue;
                const auto rva = static_cast<std::uint32_t>(global - base);
                auto& candidate = candidates[rva];
                candidate.validation = ValidateGom(memory, global);
                if (family.insert(rva).second)
                    ++candidate.families;
            }
        }
        for (const auto fallback : {0x1A233A0u, 0x21A4450u})
        {
            if (fallback >= size)
                continue;
            auto validation = ValidateGom(memory, base + fallback);
            if (!validation)
                continue;
            auto& candidate = candidates[fallback];
            candidate.fallback = true;
            candidate.validation = std::move(validation);
        }
        std::uint32_t bestRva = 0;
        Candidate* best = nullptr;
        int bestScore = -1;
        for (auto& [rva, candidate] : candidates)
        {
            if (!candidate.validation)
                candidate.validation = ValidateGom(memory, base + rva);
            if (!candidate.validation)
                continue;
            const int score = static_cast<int>(candidate.families) * 20 + (candidate.fallback ? 0 : 2) +
                              static_cast<int>((std::min<std::size_t>)(candidate.validation->liveNodes, 16));
            if (score > bestScore)
            {
                bestRva = rva;
                best = &candidate;
                bestScore = score;
            }
        }
        if (!best)
            return std::nullopt;
        return GomResult{bestRva, *best->validation};
    }

    struct ListLayout
    {
        std::uint32_t previous = 0;
        std::uint32_t next = 0;
        std::uint32_t object = 0;
        std::vector<std::uint64_t> nodes;
        std::vector<std::uint64_t> objects;
    };

    std::optional<ListLayout> ResolveListLayout(const MemoryClient& memory, std::uint64_t firstNode)
    {
        ListLayout list;
        list.previous = 0x00;
        list.next = 0x08;
        list.object = 0x10;
        std::unordered_set<std::uint64_t> visited;
        auto node = firstNode;
        for (std::size_t index = 0; index < MaximumGameObjects; ++index)
        {
            if (!Unity::IsValidAddress(node) || !visited.insert(node).second)
                break;
            std::uint64_t object = 0;
            if (!Pointer(memory, node + list.object, object))
                break;
            list.nodes.push_back(node);
            list.objects.push_back(object);
            std::uint64_t next = 0;
            if (!Pointer(memory, node + list.next, next) || next == node)
                break;
            node = next;
        }
        if (list.objects.size() < MinimumEvidence)
            return std::nullopt;
        return list;
    }

    bool ResolveGameObjectMembers(const MemoryClient& memory, const std::vector<std::uint64_t>& objects,
                                  std::uint32_t& objectClassOffset, std::uint32_t& nameOffset)
    {
        objectClassOffset = 0;
        std::size_t bestNameHits = 0;
        int bestNameScore = 0;
        for (std::uint32_t offset = 0x20; offset <= 0x120; offset += 8)
        {
            std::size_t hits = 0, characters = 0;
            for (const auto object : objects)
            {
                std::uint64_t pointer = 0;
                if (!Pointer(memory, object + offset, pointer))
                    continue;
                const auto text = ReadPrintableString(memory, pointer);
                if (!text.empty())
                {
                    ++hits;
                    characters += text.size();
                }
            }
            const int score = static_cast<int>(hits * 16 + characters);
            if (score > bestNameScore)
            {
                bestNameScore = score;
                bestNameHits = hits;
                nameOffset = offset;
            }
        }
        if (bestNameHits < MinimumEvidence)
            nameOffset = 0;
        return true;
    }

    struct ComponentPair { std::uint64_t component = 0, gameObject = 0; };
    struct ComponentLayout
    {
        std::uint32_t gameObjectOffset = 0;
        std::uint32_t sizeOffset = 0;
        std::uint32_t capacityOffset = 0;
        std::uint32_t stride = 0;
        std::uint32_t entryOffset = 0;
        std::uint32_t objectClassOffset = 0;
        std::uint32_t parentOffset = 0;
        int score = 0;
        std::vector<ComponentPair> pairs;
    };

    ComponentLayout ResolveComponentLayout(const MemoryClient& memory, const std::vector<std::uint64_t>& objects)
    {
        struct EntryLayout { std::uint32_t stride, component; };
        constexpr EntryLayout entries[] = {{0x10, 0x08}};
        constexpr std::uint32_t countOffsets[] = {0x10};
        ComponentLayout best;
        for (std::uint32_t gameObjectOffset = 0x20; gameObjectOffset <= 0x100; gameObjectOffset += 8)
            for (const auto countOffset : countOffsets)
                for (const auto entry : entries)
                {
                    ComponentLayout probe;
                    probe.gameObjectOffset = gameObjectOffset;
                    probe.sizeOffset = countOffset;
                    probe.capacityOffset = countOffset + 8;
                    probe.stride = entry.stride;
                    probe.entryOffset = entry.component;
                    std::unordered_set<std::uint64_t> seenComponents;
                    for (const auto gameObject : objects)
                    {
                        std::uint64_t array = 0, count = 0, capacity = 0;
                        if (!Pointer(memory, gameObject + gameObjectOffset, array) ||
                            !memory.TryRead(gameObject + gameObjectOffset + countOffset, count, true) || count == 0 || count > 64 ||
                            !memory.TryRead(gameObject + gameObjectOffset + probe.capacityOffset, capacity, true) || capacity < count || capacity > 4096)
                            continue;

                        for (std::uint64_t index = 0; index < (std::min<std::uint64_t>)(count, 12); ++index)
                        {
                            std::uint64_t component = 0;
                            if (Pointer(memory, array + index * entry.stride + entry.component, component) && component != gameObject &&
                                component != array && HasReadablePointer(memory, component) && seenComponents.insert(component).second)
                                probe.pairs.push_back({component, gameObject});
                        }
                    }
                    if (probe.pairs.size() < MinimumEvidence)
                        continue;

                    int bestClassHits = 0;
                    for (std::uint32_t offset = 0; offset <= 0xA0; offset += 8)
                    {
                        int hits = 0;
                        for (const auto& pair : probe.pairs)
                        {
                            std::uint64_t objectClass = 0;
                            if (Pointer(memory, pair.component + offset, objectClass) && !ReadClassName(memory, objectClass).empty())
                                ++hits;
                        }
                        if (hits > bestClassHits || (hits == bestClassHits && hits > 0 && offset > probe.objectClassOffset))
                        {
                            bestClassHits = hits;
                            probe.objectClassOffset = offset;
                        }
                    }
                    int bestParentHits = 0;
                    for (std::uint32_t offset = 0; offset <= 0xA0; offset += 8)
                    {
                        int hits = 0;
                        for (const auto& pair : probe.pairs)
                        {
                            std::uint64_t parent = 0;
                            if (memory.TryRead(pair.component + offset, parent, true) && parent == pair.gameObject)
                                ++hits;
                        }
                        if (hits > bestParentHits)
                        {
                            bestParentHits = hits;
                            probe.parentOffset = offset;
                        }
                    }
                    std::set<std::string> names;
                    int gameObjectNames = 0;
                    for (const auto& pair : probe.pairs)
                    {
                        std::uint64_t objectClass = 0;
                        if (!Pointer(memory, pair.component + probe.objectClassOffset, objectClass))
                            continue;
                        const auto name = ReadClassName(memory, objectClass);
                        if (!name.empty()) names.insert(name);
                        if (name == "GameObject") ++gameObjectNames;
                    }
                    if (bestClassHits < static_cast<int>(MinimumEvidence) || bestParentHits < static_cast<int>(MinimumEvidence) || names.size() < 2 ||
                        gameObjectNames * 4 >= bestClassHits * 3)
                        continue;
                    const auto pairCount = static_cast<int>(probe.pairs.size());
                    const int classCoverage = bestClassHits * 1000 / pairCount;
                    const int parentCoverage = bestParentHits * 1000 / pairCount;
                    probe.score = parentCoverage * 20 + classCoverage * 10 +
                                  static_cast<int>(names.size()) * 25 + (std::min)(pairCount, 256);
                    const bool canonical = entry.stride == 0x10 && entry.component == 0x08;
                    const bool bestCanonical = best.stride == 0x10 && best.entryOffset == 0x08;
                    if (probe.score > best.score || (probe.score == best.score && canonical && !bestCanonical))
                        best = std::move(probe);
                }
        if (!best.score)
            return best;

        best.pairs.clear();
        for (const auto gameObject : objects)
        {
            std::uint64_t array = 0, count = 0;
            if (!Pointer(memory, gameObject + best.gameObjectOffset, array) ||
                !memory.TryRead(gameObject + best.gameObjectOffset + best.sizeOffset, count, true) || count == 0 || count > 64)
                continue;
            for (std::uint64_t index = 0; index < count && best.pairs.size() < MaximumComponents; ++index)
            {
                std::uint64_t component = 0;
                if (Pointer(memory, array + index * best.stride + best.entryOffset, component) && component != gameObject && component != array)
                    best.pairs.push_back({component, gameObject});
            }
            if (best.pairs.size() >= MaximumComponents)
                break;
        }
        return best;
    }

    bool PlausibleTrs(const MemoryClient& memory, std::uint64_t address)
    {
        NativeTrsX value{};
        if (!memory.TryRead(address, value, true) || !value.translation.IsFinite() || !value.scale.IsFinite() ||
            !std::isfinite(value.rotation.x) || !std::isfinite(value.rotation.y) || !std::isfinite(value.rotation.z) || !std::isfinite(value.rotation.w))
            return false;
        const double norm = static_cast<double>(value.rotation.x) * value.rotation.x + static_cast<double>(value.rotation.y) * value.rotation.y +
                            static_cast<double>(value.rotation.z) * value.rotation.z + static_cast<double>(value.rotation.w) * value.rotation.w;
        return norm > 0.25 && norm < 2.25 && std::abs(value.translation.x) < 100000.0f && std::abs(value.translation.y) < 100000.0f &&
               std::abs(value.translation.z) < 100000.0f && std::abs(value.scale.x) < 1000.0f && std::abs(value.scale.y) < 1000.0f &&
               std::abs(value.scale.z) < 1000.0f;
    }

    bool LooksLikeParentArray(const MemoryClient& memory, std::uint64_t address)
    {
        std::array<std::int32_t, 8> values{};
        if (!memory.Read(address, values.data(), sizeof(values), true) || values[0] != -1)
            return false;
        return std::count_if(values.begin(), values.end(), [](const auto value) { return value >= -1 && value < 1'000'000; }) >= 6;
    }

    bool LooksLikeHierarchy(const MemoryClient& memory, std::uint64_t hierarchy)
    {
        bool vertices = false, parents = false;
        for (std::uint32_t offset = 0; offset <= 0x120; offset += 8)
        {
            std::uint64_t pointer = 0;
            if (!Pointer(memory, hierarchy + offset, pointer))
                continue;
            vertices = vertices || PlausibleTrs(memory, pointer);
            parents = parents || LooksLikeParentArray(memory, pointer);
            if (vertices && parents)
                return true;
        }
        return false;
    }

    struct TransformSample { std::uint64_t objectClass = 0, internal = 0, hierarchy = 0; };

    std::vector<std::uint64_t> ResolvePlayerTransformInstances(const MemoryClient& memory)
    {
        using namespace ArenaOffsets;
        std::vector<std::uint64_t> instances;
        std::uint64_t gameBase = 0, table = 0, ownerClass = 0, statics = 0, localPlayer = 0, world = 0, playerList = 0, playerArray = 0;
        std::int32_t playerCount = 0;
        if (!Special::TypeInfoTableRva || !memory.ModuleBase(TargetProfile::GameAssemblyModule, gameBase) ||
            !Pointer(memory, gameBase + Special::TypeInfoTableRva, table) ||
            !Pointer(memory, table + static_cast<std::uint64_t>(Special::GamePlayerOwnerTypeIndex) * 8, ownerClass) ||
            !Pointer(memory, ownerClass + Il2CppClass::StaticFields, statics) ||
            !Pointer(memory, statics + GamePlayerOwner::MyPlayer, localPlayer) ||
            !Pointer(memory, localPlayer + Player::GameWorld, world) ||
            !Pointer(memory, world + ClientLocalGameWorld::RegisteredPlayers, playerList) ||
            !Pointer(memory, playerList + UnityOffsets::ManagedList::ItemsPtr, playerArray) ||
            !memory.TryRead(playerList + UnityOffsets::ManagedList::Count, playerCount, true) || playerCount <= 0 || playerCount > 64)
            return instances;

        std::vector<std::uint64_t> players(static_cast<std::size_t>(playerCount));
        if (!memory.Read(playerArray + UnityOffsets::ManagedArray::FirstElement, players.data(), players.size() * sizeof(players[0]), true))
            return {};

        std::unordered_set<std::uint64_t> seen;
        for (const auto player : players)
        {
            if (!Unity::IsValidAddress(player) || player == localPlayer)
                continue;
            std::uint64_t body = 0, skeleton = 0, values = 0, bones = 0;
            if (!Pointer(memory, player + ObservedPlayerView::PlayerBody, body) ||
                !Pointer(memory, body + PlayerBody::SkeletonRootJoint, skeleton) ||
                !Pointer(memory, skeleton + DizSkinningSkeleton::Values, values) ||
                !Pointer(memory, values + UnityOffsets::ManagedList::ItemsPtr, bones))
                continue;

            for (const auto bone : Unity::SkeletonBones)
            {
                std::uint64_t component = 0, native = 0;
                if (!Pointer(memory, bones + UnityOffsets::ManagedArray::FirstElement + static_cast<std::uint32_t>(bone) * UnityOffsets::ManagedArray::ElementSize,
                             component) ||
                    !Pointer(memory, component + 0x10, native) || !seen.insert(component).second)
                    continue;
                instances.push_back(component);
                if (instances.size() >= 16)
                    return instances;
            }
        }
        return instances;
    }

    bool ValidateParentChain(const MemoryClient& memory, std::uint64_t vertices, std::uint64_t parents, std::int32_t index, int& depth)
    {
        if (index < 0 || index >= 1'000'000)
            return false;
        std::unordered_set<std::int32_t> visited;
        auto current = index;
        for (depth = 0; depth < 128; ++depth)
        {
            if (current < 0 || current >= 1'000'000 || !visited.insert(current).second ||
                !PlausibleTrs(memory, vertices + static_cast<std::uint64_t>(current) * sizeof(NativeTrsX)))
                return false;
            std::int32_t parent = -2;
            if (!memory.TryRead(parents + static_cast<std::uint64_t>(current) * sizeof(parent), parent, true))
                return false;
            if (parent == -1)
            {
                ++depth;
                return true;
            }
            current = parent;
        }
        return false;
    }

    bool ResolveTransforms(const MemoryClient& memory, const ComponentLayout& components,
                           const std::vector<std::uint64_t>& playerTransformInstances, ArenaUnityLayout& result)
    {
        std::vector<std::uint64_t> transformInstances = playerTransformInstances;
        std::unordered_set<std::uint64_t> seen;
        seen.insert(transformInstances.begin(), transformInstances.end());
        for (const auto& pair : components.pairs)
        {
            std::uint64_t objectClass = 0;
            if (!Pointer(memory, pair.component + components.objectClassOffset, objectClass))
                continue;
            const auto name = ReadClassName(memory, objectClass);

            if ((name == "Transform" || name == "RectTransform") && seen.insert(pair.component).second)
            {
                transformInstances.push_back(pair.component);
                if (transformInstances.size() >= 32)
                    break;
            }
        }
        if (transformInstances.size() < MinimumEvidence)
            return false;

        std::uint32_t bestInternalOffset = 0, bestHierarchyOffset = 0;
        int bestHierarchyScore = 0;
        std::vector<TransformSample> bestSamples;
        std::map<std::uint64_t, bool> hierarchyCache;
        const auto hierarchyValid = [&](const std::uint64_t hierarchy)
        {
            const auto found = hierarchyCache.find(hierarchy);
            if (found != hierarchyCache.end()) return found->second;
            const bool valid = LooksLikeHierarchy(memory, hierarchy);
            hierarchyCache.emplace(hierarchy, valid);
            return valid;
        };
        for (std::uint32_t internalOffset = 0; internalOffset <= 0x40; internalOffset += 8)
        {
            std::vector<TransformSample> internalSamples;
            for (const auto transformInstance : transformInstances)
            {
                std::uint64_t internal = 0;
                if (Pointer(memory, transformInstance + internalOffset, internal) && internal != transformInstance)
                    internalSamples.push_back({transformInstance, internal, 0});
            }
            if (internalSamples.size() < MinimumEvidence)
                continue;
            for (std::uint32_t hierarchyOffset = 0; hierarchyOffset <= 0x200; hierarchyOffset += 8)
            {
                std::vector<TransformSample> samples;
                std::set<std::uint64_t> hierarchies;
                for (auto sample : internalSamples)
                {
                    if (Pointer(memory, sample.internal + hierarchyOffset, sample.hierarchy) && hierarchyValid(sample.hierarchy))
                    {
                        samples.push_back(sample);
                        hierarchies.insert(sample.hierarchy);
                    }
                }
                const int score = static_cast<int>(samples.size()) * 20 - static_cast<int>(hierarchies.size());
                if (samples.size() >= MinimumEvidence && score > bestHierarchyScore)
                {
                    bestHierarchyScore = score;
                    bestInternalOffset = internalOffset;
                    bestHierarchyOffset = hierarchyOffset;
                    bestSamples = std::move(samples);
                }
            }
        }
        if (bestSamples.size() < MinimumEvidence)
            return false;

        std::vector<std::uint32_t> vertexOffsets, parentOffsets;
        for (std::uint32_t offset = 0; offset <= 0x120; offset += 8)
        {
            std::size_t vertexHits = 0, parentHits = 0;
            for (const auto& sample : bestSamples)
            {
                std::uint64_t pointer = 0;
                if (!Pointer(memory, sample.hierarchy + offset, pointer))
                    continue;
                if (PlausibleTrs(memory, pointer)) ++vertexHits;
                if (LooksLikeParentArray(memory, pointer)) ++parentHits;
            }
            if (vertexHits >= MinimumEvidence) vertexOffsets.push_back(offset);
            if (parentHits >= MinimumEvidence) parentOffsets.push_back(offset);
        }
        if (vertexOffsets.empty() || parentOffsets.empty())
            return false;

        struct JointCandidate
        {
            std::uint32_t verticesOffset = 0, parentsOffset = 0, indexOffset = 0;
            int successes = 0, distinct = 0, totalDepth = 0;
        } best;
        for (const auto verticesOffset : vertexOffsets)
            for (const auto parentsOffset : parentOffsets)
            {
                if (verticesOffset == parentsOffset)
                    continue;

                const std::uint32_t indexOffset = bestHierarchyOffset + 8;
                {
                    JointCandidate candidate{verticesOffset, parentsOffset, indexOffset};
                    std::set<std::int32_t> distinct;
                    for (const auto& sample : bestSamples)
                    {
                        std::int32_t index = -1;
                        std::uint64_t vertices = 0, parents = 0;
                        int depth = 0;
                        if (!memory.TryRead(sample.internal + indexOffset, index, true) ||
                            !Pointer(memory, sample.hierarchy + verticesOffset, vertices) || !Pointer(memory, sample.hierarchy + parentsOffset, parents) ||
                            !ValidateParentChain(memory, vertices, parents, index, depth))
                            continue;
                        ++candidate.successes;
                        candidate.totalDepth += depth;
                        distinct.insert(index);
                    }
                    candidate.distinct = static_cast<int>(distinct.size());
                    const auto score = [](const JointCandidate& value)
                    {
                        return value.successes * 10000 + value.distinct * 100 - value.totalDepth;
                    };
                    if (score(candidate) > score(best))
                        best = candidate;
                }
            }
        if (best.successes < static_cast<int>(MinimumEvidence) || best.distinct < 2)
            return false;

        result.managedNativePointer = bestInternalOffset;
        result.objectClassTransformInternal = bestInternalOffset;
        result.transformAccessHierarchy = bestHierarchyOffset;
        result.transformAccessIndex = best.indexOffset;
        result.transformHierarchyVertices = best.verticesOffset;
        result.transformHierarchyIndices = best.parentsOffset;


        int bestWorldHits = 0;
        std::uint32_t bestWorldOffset = 0;
        for (std::uint32_t offset = 0x20; offset <= 0x120; offset += 0x10)
        {
            int hits = 0;
            for (const auto& sample : bestSamples)
            {
                Unity::Vector3 position{};
                Unity::Quaternion rotation{};
                if (!memory.TryRead(sample.hierarchy + offset, position, true) ||
                    !memory.TryRead(sample.hierarchy + offset + 0x10, rotation, true) || !position.IsFinite() ||
                    std::abs(position.x) >= 4096.0f || std::abs(position.y) >= 4096.0f || std::abs(position.z) >= 4096.0f)
                    continue;
                const float norm = rotation.x * rotation.x + rotation.y * rotation.y + rotation.z * rotation.z + rotation.w * rotation.w;
                if (std::isfinite(norm) && norm > 0.5f && norm < 1.5f)
                    ++hits;
            }
            if (hits > bestWorldHits)
            {
                bestWorldHits = hits;
                bestWorldOffset = offset;
            }
        }
        if (bestWorldHits >= static_cast<int>(MinimumEvidence))
        {
            result.transformHierarchyWorldPosition = bestWorldOffset;
            result.transformHierarchyWorldRotation = bestWorldOffset + 0x10;
        }
        else
        {
            return false;
        }
        return true;
    }
}

bool ArenaUnityResolver::Resolve(const MemoryClient& memory, ArenaUnityLayout& result, std::string& error)
{
    result = {};
    std::uint64_t base = 0, size = 0;
    if (!memory.ModuleInfo(TargetProfile::UnityPlayerModule, base, size))
    {
        error = "UnityPlayer.dll is unavailable.";
        return false;
    }
    result.version = ReadUnityVersion(memory, base, size);
    if (result.version.empty())
    {
        error = "Unity version was not found in Arena UnityPlayer.dll.";
        return false;
    }
    const auto gom = ResolveGameObjectManager(memory, base, size);
    if (!gom)
    {
        error = "Arena GameObjectManager was not uniquely resolved and live-validated.";
        return false;
    }
    const auto list = ResolveListLayout(memory, gom->validation.activeNode);
    if (!list)
    {
        error = "Arena GameObjectManager linked-list layout was not resolved.";
        return false;
    }
    std::uint32_t objectClass = 0, name = 0;
    if (!ResolveGameObjectMembers(memory, list->objects, objectClass, name))
    {
        error = "Arena native GameObject fields were not cross-validated.";
        return false;
    }
    result.gameObjectManagerRva = gom->rva;
    result.gameObjectManagerLastActiveNode = gom->validation.lastOffset;
    result.gameObjectManagerActiveNodes = gom->validation.activeOffset;
    result.linkedListPrevious = list->previous;
    result.linkedListNext = list->next;
    result.linkedListThisObject = list->object;
    result.gameObjectObjectClass = objectClass;
    result.gameObjectName = name;

    const auto playerTransforms = ResolvePlayerTransformInstances(memory);
    const auto components = ResolveComponentLayout(memory, list->objects);
    if (components.score)
    {
        result.gameObjectComponents = components.gameObjectOffset;
        result.componentObjectClass = components.objectClassOffset;
        result.componentGameObject = components.parentOffset;
        result.componentArraySize = components.sizeOffset;
        result.componentArrayCapacity = components.capacityOffset;
        result.componentArrayEntryComponent = components.entryOffset;
        result.componentArrayEntryStride = components.stride;
    }
    if (!ResolveTransforms(memory, components, playerTransforms, result))
    {
        error = "Arena TransformAccess/TransformHierarchy layout was not resolved from live player bones (" + std::to_string(playerTransforms.size()) +
                " Transform samples). Start an active match with remote players spawned and retry.";
        return false;
    }
    error.clear();
    return true;
}
