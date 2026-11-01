#include "RuntimeResolver.h"

#include "ArenaUnityResolver.h"
#include "Offsets.h"
#include "TargetProfile.h"
#include "../Core/Logging/Log.h"
#include "../Memory/MemoryClient.h"
#include "../Unity/Types.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace
{
    constexpr std::size_t MaxNameLength = 128;
    std::uint64_t lastCameraDiagnosticsFingerprint = 0;
    std::chrono::steady_clock::time_point lastCameraDiagnosticsTime{};

    struct ClassNamePointers
    {
        std::uint64_t name = 0, nameSpace = 0;
    };
    struct RawFieldInfo
    {
        std::uint64_t name = 0;
        std::uint64_t type = 0;
        std::uint64_t parent = 0;
        std::int32_t offset = 0;
        std::uint32_t token = 0;
    };
    static_assert(sizeof(RawFieldInfo) == 0x20);

    struct RawMethodInfo
    {
        std::uint64_t methodPointer = 0;
        std::array<std::byte, 0x10> unused{};
        std::uint64_t name = 0;
    };
    static_assert(sizeof(RawMethodInfo) == 0x20);

    struct RawIl2CppType
    {
        std::uint64_t data = 0;
        std::uint16_t attributes = 0;
        std::uint8_t type = 0;
        std::uint8_t bitfield = 0;
        std::uint32_t padding = 0;
    };
    static_assert(sizeof(RawIl2CppType) == 0x10);

    bool Pointer(const MemoryClient& memory, std::uint64_t address, std::uint64_t& value)
    {
        return memory.TryRead(address, value, true) && Unity::IsValidAddress(value);
    }

    std::string HexOffset(const std::uint64_t value)
    {
        std::ostringstream text;
        text << "0x" << std::uppercase << std::hex << value;
        return text.str();
    }

    std::uint64_t ReadUnsignedJson(const nlohmann::json& value)
    {
        if (value.is_number_unsigned())
            return value.get<std::uint64_t>();
        if (value.is_number_integer())
        {
            const auto number = value.get<std::int64_t>();
            if (number < 0)
                throw std::out_of_range("negative offset value");
            return static_cast<std::uint64_t>(number);
        }
        if (!value.is_string())
            throw std::invalid_argument("offset value is not an integer or hexadecimal string");

        const auto text = value.get<std::string>();
        const bool hexadecimal = text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
        const auto digits = hexadecimal ? std::string_view(text).substr(2) : std::string_view(text);
        if (digits.empty())
            throw std::invalid_argument("empty offset value");
        std::uint64_t number = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number, hexadecimal ? 16 : 10);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size())
            throw std::invalid_argument("invalid offset value");
        return number;
    }

    std::uint32_t ReadUnsignedJson32(const nlohmann::json& value)
    {
        const auto number = ReadUnsignedJson(value);
        if (number > (std::numeric_limits<std::uint32_t>::max)())
            throw std::out_of_range("offset value exceeds 32 bits");
        return static_cast<std::uint32_t>(number);
    }

    std::string BufferString(const std::array<char, MaxNameLength>& buffer)
    {
        const auto end = std::find(buffer.begin(), buffer.end(), '\0');
        if (end == buffer.begin() || end == buffer.end())
            return {};
        for (auto it = buffer.begin(); it != end; ++it)
        {
            const auto c = static_cast<unsigned char>(*it);
            if (c < 0x20 || c > 0x7E)
                return {};
        }
        return std::string(buffer.begin(), end);
    }

    bool ReadCString(const MemoryClient& memory, std::uint64_t address, std::string& value)
    {
        value.clear();
        if (!Unity::IsValidAddress(address))
            return false;
        std::array<char, MaxNameLength> buffer{};
        if (!memory.Read(address, buffer.data(), buffer.size(), true))
            return false;
        value = BufferString(buffer);
        return !value.empty();
    }

    bool IsValidClass(const MemoryClient& memory, std::uint64_t klass)
    {
        std::uint64_t name = 0;
        std::string text;
        return Pointer(memory, klass + ArenaOffsets::Il2CppClass::Name, name) && ReadCString(memory, name, text);
    }

    bool ProbeTable(const MemoryClient& memory, std::uint64_t table, std::size_t start, std::size_t count, std::size_t required)
    {
        std::vector<std::uint64_t> pointers(count);
        if (!memory.Read(table + start * sizeof(std::uint64_t), pointers.data(), pointers.size() * sizeof(std::uint64_t), true))
            return false;
        std::size_t valid = 0;
        for (const auto pointer : pointers)
            if (IsValidClass(memory, pointer) && ++valid >= required)
                return true;
        return false;
    }

    bool ValidateTypeInfoTable(const MemoryClient& memory, std::uint64_t base, std::uint64_t rva)
    {
        std::uint64_t table = 0;
        return rva && Pointer(memory, base + rva, table) && ProbeTable(memory, table, 0, 16, 8) && ProbeTable(memory, table, 5000, 8, 3);
    }

    std::uint64_t DecodeRipRelativeRva(const MemoryClient& memory, std::uint64_t instruction, std::uint32_t displacementOffset, std::uint32_t instructionLength,
                                       std::uint64_t moduleBase, std::uint64_t moduleSize)
    {
        std::int32_t displacement = 0;
        if (!memory.TryRead(instruction + displacementOffset, displacement, true))
            return 0;
        const auto target = static_cast<std::uint64_t>(static_cast<std::int64_t>(instruction + instructionLength) + displacement);
        if (target <= moduleBase || target >= moduleBase + moduleSize)
            return 0;
        return target - moduleBase;
    }

    bool ResolveTypeInfoTable(MemoryClient& memory, std::uint64_t base, std::uint64_t size)
    {
        struct Signature
        {
            const char* bytes;
            std::uint32_t relOffset;
            std::uint32_t length;
            std::size_t limit;
        };
        constexpr Signature primary[] = {
            {"48 8B 05 ? ? ? ? ? ? ? ? ? ? ? 90 48 85 DB 75 ? 48 8D 2D ? ? ? ? 48 89 6C 24 ? 48 8B CD E8 ? ? ? ? 90 ? ? ? 48 85 DB 75 ? 8B CF", 3, 7, 64},
            {"48 8B 0D ? ? ? ? 48 63 D0 ? ? ? ? 48 85 C9 74", 3, 7, 64},
            {"48 89 05 ? ? ? ? 4C 8B 05 ? ? ? ? 48 8B 05 ? ? ? ? 48 63 48 ? BA ? ? ? ? 41 FF D0 48 89 05 ? ? ? ?", 3, 7, 64},
        };
        
        constexpr Signature lastResort[] = {
            {"48 8B 05 ? ? ? ?", 3, 7, 20000}, {"48 8B 0D ? ? ? ?", 3, 7, 20000}, {"48 8B 15 ? ? ? ?", 3, 7, 20000}, {"4C 8B 05 ? ? ? ?", 3, 7, 20000},
            {"4C 8B 0D ? ? ? ?", 3, 7, 20000}, {"48 89 05 ? ? ? ?", 3, 7, 20000}, {"48 89 0D ? ? ? ?", 3, 7, 20000}, {"4C 89 05 ? ? ? ?", 3, 7, 20000},
        };

        std::vector<std::uint64_t> candidates;
        std::unordered_set<std::uint64_t> seen;
        const auto scan = [&](const auto& signatures)
        {
            for (const auto& signature : signatures)
                for (const auto address : memory.FindSignatures(TargetProfile::GameAssemblyModule, signature.bytes, signature.limit))
                {
                    const auto rva = DecodeRipRelativeRva(memory, address, signature.relOffset, signature.length, base, size);
                    if (rva && seen.insert(rva).second)
                        candidates.push_back(rva);
                }
        };
        scan(primary);
        if (candidates.empty())
            scan(lastResort);
        Log::Write("Resolver: TypeInfo scan produced " + std::to_string(candidates.size()) + " candidate globals.");
        if (candidates.empty())
            return false;

        for (int attempt = 0; attempt < 30; ++attempt)
        {
            for (const auto rva : candidates)
            {
                if (!ValidateTypeInfoTable(memory, base, rva))
                    continue;
                ArenaOffsets::Special::TypeInfoTableRva = rva;
                Log::Write("Resolver: TypeInfoTable RVA = 0x" +
                           [&]
                           {
                               char value[24]{};
                               std::snprintf(value, sizeof(value), "%llX", static_cast<unsigned long long>(rva));
                               return std::string(value);
                           }());
                return true;
            }
            std::this_thread::sleep_for(attempt < 10 ? std::chrono::seconds(1) : std::chrono::seconds(2));
        }
        return false;
    }

    using ClassMap = std::unordered_map<std::string, std::vector<std::uint64_t>>;
    std::unordered_map<std::uint64_t, std::uint32_t> classTypeIndices;

    ClassMap ReadTargetClasses(const MemoryClient& memory, std::uint64_t table)
    {
        const std::unordered_set<std::string> targetNames = {"GamePlayerOwner",
                                                             "GameWorld",
                                                             "ObservedPlayerView",
                                                             "ObservedPlayerController",
                                                             "InventoryController",
                                                             "Inventory",
                                                             "CompoundItem",
                                                             "Slot",
                                                             "Item",
                                                             "ItemTemplate",
                                                             "Player",
                                                             "FirearmController",
                                                             "Firearms",
                                                             "BifacialTransform",
                                                             "PlayerBones",
                                                             "ProceduralWeaponAnimation",
                                                             "PlayerSpring",
                                                             "MovementContext",
                                                             "ObservedPlayerMovementController",
                                                             "ObservedPlayerStateContext",
                                                             "PlayerBody",
                                                             "Skeleton",
                                                             "Vector2",
                                                             "CameraManager",
                                                             "OpticCameraManager",
                                                             "OpticSight",
                                                             "SightNBone",
                                                             "SightComponent",
                                                             "SightModTemplate",
                                                             "SightInterface"};
        ClassMap classes;
        classTypeIndices.clear();
        constexpr std::size_t chunkSize = 2048;
        constexpr std::size_t maxClasses = 50000;
        for (std::size_t offset = 0; offset < maxClasses; offset += chunkSize)
        {
            std::vector<std::uint64_t> pointers((std::min)(chunkSize, maxClasses - offset));
            if (!memory.Read(table + offset * 8, pointers.data(), pointers.size() * sizeof(std::uint64_t), true))
                break;
            std::vector<std::size_t> valid;
            valid.reserve(pointers.size());
            for (std::size_t i = 0; i < pointers.size(); ++i)
                if (Unity::IsValidAddress(pointers[i]))
                    valid.push_back(i);
            if (valid.empty())
                break;

            std::vector<ClassNamePointers> headers(valid.size());
            std::vector<MemoryClient::ScatterEntry> headerReads;
            headerReads.reserve(valid.size());
            for (std::size_t i = 0; i < valid.size(); ++i)
                headerReads.push_back({pointers[valid[i]] + ArenaOffsets::Il2CppClass::Name, &headers[i], sizeof(headers[i])});
            memory.ReadScatter(headerReads, true);

            std::vector<std::array<char, MaxNameLength>> names(valid.size()), namespaces(valid.size());
            std::vector<MemoryClient::ScatterEntry> stringReads;
            stringReads.reserve(valid.size() * 2);
            for (std::size_t i = 0; i < valid.size(); ++i)
            {
                if (Unity::IsValidAddress(headers[i].name))
                    stringReads.push_back({headers[i].name, names[i].data(), static_cast<std::uint32_t>(names[i].size())});
                if (Unity::IsValidAddress(headers[i].nameSpace))
                    stringReads.push_back({headers[i].nameSpace, namespaces[i].data(), static_cast<std::uint32_t>(namespaces[i].size())});
            }
            memory.ReadScatter(stringReads, true);
            for (std::size_t i = 0; i < valid.size(); ++i)
            {
                const auto name = BufferString(names[i]);
                if (!targetNames.contains(name))
                    continue;
                const auto nameSpace = BufferString(namespaces[i]);
                const auto remember = [&](const std::string& key)
                {
                    auto& matches = classes[key];
                    if (std::find(matches.begin(), matches.end(), pointers[valid[i]]) == matches.end())
                        matches.push_back(pointers[valid[i]]);
                };
                remember(name);
                classTypeIndices[pointers[valid[i]]] = static_cast<std::uint32_t>(offset + valid[i]);
                if (!nameSpace.empty())
                    remember(nameSpace + "." + name);
                if (name == "GamePlayerOwner")
                    ArenaOffsets::Special::GamePlayerOwnerTypeIndex = static_cast<std::uint32_t>(offset + valid[i]);
            }
        }
        return classes;
    }

    std::unordered_map<std::string, std::uint32_t> ReadFields(const MemoryClient& memory, std::uint64_t klass)
    {
        std::unordered_map<std::string, std::uint32_t> result;
        std::uint16_t count = 0;
        std::uint64_t fields = 0;
        if (!memory.TryRead(klass + ArenaOffsets::Il2CppClass::FieldCount, count, true) || count == 0 || count > 4096 ||
            !Pointer(memory, klass + ArenaOffsets::Il2CppClass::Fields, fields))
            return result;
        std::vector<RawFieldInfo> raw(count);
        if (!memory.Read(fields, raw.data(), raw.size() * sizeof(RawFieldInfo), true))
            return result;
        std::vector<std::array<char, MaxNameLength>> names(count);
        std::vector<MemoryClient::ScatterEntry> reads;
        for (std::size_t i = 0; i < raw.size(); ++i)
            if (Unity::IsValidAddress(raw[i].name))
                reads.push_back({raw[i].name, names[i].data(), static_cast<std::uint32_t>(names[i].size())});
        memory.ReadScatter(reads, true);
        for (std::size_t i = 0; i < raw.size(); ++i)
        {
            const auto name = BufferString(names[i]);
            if (!name.empty() && raw[i].offset >= 0 && raw[i].offset < 0x4000)
                result.try_emplace(name, static_cast<std::uint32_t>(raw[i].offset));
        }
        return result;
    }

    std::unordered_map<std::string, std::uint32_t> ReadMethods(const MemoryClient& memory, std::uint64_t klass, std::uint64_t moduleBase, std::uint64_t moduleSize)
    {
        std::unordered_map<std::string, std::uint32_t> result;
        std::uint16_t count = 0;
        std::uint64_t methods = 0;
        if (!memory.TryRead(klass + ArenaOffsets::Il2CppClass::MethodCount, count, true) || count == 0 || count > 4096 ||
            !Pointer(memory, klass + ArenaOffsets::Il2CppClass::Methods, methods))
            return result;
        std::vector<std::uint64_t> methodPointers(count);
        if (!memory.Read(methods, methodPointers.data(), methodPointers.size() * sizeof(std::uint64_t), true))
            return result;
        std::vector<RawMethodInfo> info(count);
        std::vector<MemoryClient::ScatterEntry> infoReads;
        for (std::size_t i = 0; i < methodPointers.size(); ++i)
            if (Unity::IsValidAddress(methodPointers[i]))
                infoReads.push_back({methodPointers[i], &info[i], sizeof(info[i])});
        memory.ReadScatter(infoReads, true);
        std::vector<std::array<char, MaxNameLength>> names(count);
        std::vector<MemoryClient::ScatterEntry> nameReads;
        for (std::size_t i = 0; i < info.size(); ++i)
            if (Unity::IsValidAddress(info[i].name))
                nameReads.push_back({info[i].name, names[i].data(), static_cast<std::uint32_t>(names[i].size())});
        memory.ReadScatter(nameReads, true);
        for (std::size_t i = 0; i < info.size(); ++i)
        {
            if (info[i].methodPointer < moduleBase || info[i].methodPointer >= moduleBase + moduleSize)
                continue;
            const auto name = BufferString(names[i]);
            if (!name.empty())
                result.try_emplace(name, static_cast<std::uint32_t>(info[i].methodPointer - moduleBase));
        }
        return result;
    }

    std::uint64_t FindClass(const ClassMap& classes, std::initializer_list<const char*> names)
    {
        for (const auto name : names)
        {
            const auto it = classes.find(name);
            if (it != classes.end() && !it->second.empty())
                return it->second.front();
        }
        return 0;
    }

    std::vector<std::uint64_t> ClassHierarchy(const MemoryClient& memory, std::uint64_t klass)
    {
        std::vector<std::uint64_t> result;
        std::unordered_set<std::uint64_t> seen;
        for (int depth = 0; depth < 32 && Unity::IsValidAddress(klass) && seen.insert(klass).second; ++depth)
        {
            result.push_back(klass);
            std::uint64_t parent = 0;
            if (!Pointer(memory, klass + ArenaOffsets::Il2CppClass::Parent, parent))
                break;
            klass = parent;
        }
        return result;
    }

    bool DecodeGetterFieldOffset(const MemoryClient& memory, std::uint64_t address, std::uint32_t& offset)
    {
        for (int depth = 0; depth < 3 && Unity::IsValidAddress(address); ++depth)
        {
            std::array<std::uint8_t, 64> code{};
            if (!memory.Read(address, code.data(), code.size(), true))
                return false;

            std::size_t start = 0;
            while (start < 8 && (code[start] == 0x90 || code[start] == 0xCC))
                ++start;
            if (start + 4 <= code.size() && code[start] == 0xF3 && code[start + 1] == 0x0F && code[start + 2] == 0x1E && code[start + 3] == 0xFA)
                start += 4;

            if (start + 5 <= code.size() && code[start] == 0xE9)
            {
                std::int32_t displacement = 0;
                std::memcpy(&displacement, code.data() + start + 1, sizeof(displacement));
                address = static_cast<std::uint64_t>(static_cast<std::int64_t>(address + start + 5) + displacement);
                continue;
            }
            if (start + 6 <= code.size() && code[start] == 0xFF && code[start + 1] == 0x25)
            {
                std::int32_t displacement = 0;
                std::memcpy(&displacement, code.data() + start + 2, sizeof(displacement));
                const auto slot = static_cast<std::uint64_t>(static_cast<std::int64_t>(address + start + 6) + displacement);
                if (!Pointer(memory, slot, address))
                    return false;
                continue;
            }

            const auto hasNearbyReturn = [&](std::size_t instructionEnd)
            {
                const auto limit = (std::min)(code.size(), instructionEnd + 12);
                return std::find(code.begin() + instructionEnd, code.begin() + limit, static_cast<std::uint8_t>(0xC3)) != code.begin() + limit;
            };
            const auto accept = [&](std::uint32_t candidate, std::size_t instructionEnd)
            {
                if (candidate < 0x8 || candidate >= 0x4000 || !hasNearbyReturn(instructionEnd))
                    return false;
                offset = candidate;
                return true;
            };

            for (std::size_t i = start; i + 7 < code.size() && i < start + 32; ++i)
            {
                // mov rax,[rcx+imm8/imm32] -- pointer and 8-byte value-type getters.
                if (code[i] == 0x48 && code[i + 1] == 0x8B && code[i + 2] == 0x41 && accept(code[i + 3], i + 4))
                    return true;
                if (code[i] == 0x48 && code[i + 1] == 0x8B && code[i + 2] == 0x81)
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 3, sizeof(candidate));
                    if (accept(candidate, i + 7))
                        return true;
                }
                // A value-type return uses RCX for the hidden result pointer and RDX for `this` on Windows x64.
                if (code[i] == 0x48 && code[i + 1] == 0x8B && code[i + 2] == 0x42 && accept(code[i + 3], i + 4))
                    return true;
                if (code[i] == 0x48 && code[i + 1] == 0x8B && code[i + 2] == 0x82)
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 3, sizeof(candidate));
                    if (accept(candidate, i + 7))
                        return true;
                }
                // mov eax,[rcx+imm8/imm32] -- scalar getters retained for layout changes.
                if (code[i] == 0x8B && code[i + 1] == 0x41 && accept(code[i + 2], i + 3))
                    return true;
                if (code[i] == 0x8B && code[i + 1] == 0x81)
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 2, sizeof(candidate));
                    if (accept(candidate, i + 6))
                        return true;
                }
                // Property setters encode the same displacement as a store through `this` in RCX.
                if (code[i] == 0x48 && code[i + 1] == 0x89 && code[i + 2] == 0x51 && accept(code[i + 3], i + 4))
                    return true;
                if (code[i] == 0x48 && code[i + 1] == 0x89 && code[i + 2] == 0x91)
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 3, sizeof(candidate));
                    if (accept(candidate, i + 7))
                        return true;
                }
                // movsd/movq loads used by IL2CPP for two-float Vector2 returns.
                if ((code[i] == 0xF2 || code[i] == 0xF3) && code[i + 1] == 0x0F &&
                    (code[i + 2] == 0x10 || code[i + 2] == 0x7E) &&
                    (code[i + 3] == 0x41 || code[i + 3] == 0x42) && accept(code[i + 4], i + 5))
                    return true;
                if ((code[i] == 0xF2 || code[i] == 0xF3) && code[i + 1] == 0x0F &&
                    (code[i + 2] == 0x10 || code[i + 2] == 0x7E) &&
                    (code[i + 3] == 0x81 || code[i + 3] == 0x82))
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 4, sizeof(candidate));
                    if (accept(candidate, i + 8))
                        return true;
                }
                // movq/movsd stores used by Vector2 setters.
                if ((code[i] == 0x66 || code[i] == 0xF2) && code[i + 1] == 0x0F &&
                    (code[i + 2] == 0xD6 || code[i + 2] == 0x11) && code[i + 3] == 0x49 && accept(code[i + 4], i + 5))
                    return true;
                if ((code[i] == 0x66 || code[i] == 0xF2) && code[i + 1] == 0x0F &&
                    (code[i + 2] == 0xD6 || code[i + 2] == 0x11) && code[i + 3] == 0x89)
                {
                    std::uint32_t candidate = 0;
                    std::memcpy(&candidate, code.data() + i + 4, sizeof(candidate));
                    if (accept(candidate, i + 8))
                        return true;
                }
            }
            return false;
        }
        return false;
    }

    bool TryFieldOffsetByClassType(const MemoryClient& memory, const ClassMap& classes, std::initializer_list<const char*> ownerNames,
                                   std::initializer_list<const char*> fieldTypeNames, std::uint32_t& target, bool selectLowest = false)
    {
        std::unordered_set<std::uint64_t> acceptedTypes;
        for (const auto typeName : fieldTypeNames)
        {
            const auto matches = classes.find(typeName);
            if (matches == classes.end())
                continue;
            for (const auto klass : matches->second)
            {
                acceptedTypes.insert(klass);
                if (const auto index = classTypeIndices.find(klass); index != classTypeIndices.end())
                    acceptedTypes.insert(index->second);
                std::uint64_t classType = 0;
                if (Pointer(memory, klass + 0x20, classType))
                    acceptedTypes.insert(classType);
            }
        }
        if (acceptedTypes.empty())
            return false;

        std::set<std::uint32_t> candidates;
        std::unordered_set<std::uint64_t> checkedOwners;
        for (const auto ownerName : ownerNames)
        {
            const auto owners = classes.find(ownerName);
            if (owners == classes.end())
                continue;
            for (const auto rootOwner : owners->second)
            {
                for (const auto owner : ClassHierarchy(memory, rootOwner))
                {
                    if (!checkedOwners.insert(owner).second)
                        continue;
                    std::uint16_t count = 0;
                    std::uint64_t fields = 0;
                    if (!memory.TryRead(owner + ArenaOffsets::Il2CppClass::FieldCount, count, true) || count == 0 || count > 4096 ||
                        !Pointer(memory, owner + ArenaOffsets::Il2CppClass::Fields, fields))
                        continue;
                    std::vector<RawFieldInfo> raw(count);
                    if (!memory.Read(fields, raw.data(), raw.size() * sizeof(RawFieldInfo), true))
                        continue;
                    for (const auto& field : raw)
                    {
                        if (field.offset < 0x8 || field.offset >= 0x4000 || !Unity::IsValidAddress(field.type))
                            continue;
                        RawIl2CppType type{};
                        if (!memory.TryRead(field.type, type, true) || (type.type != 0x11 && type.type != 0x12))
                            continue;
                        if (acceptedTypes.contains(type.data))
                            candidates.insert(static_cast<std::uint32_t>(field.offset));
                    }
                }
            }
        }
        if (candidates.empty() || (candidates.size() != 1 && !selectLowest))
            return false;
        target = *candidates.begin();
        Log::Write(std::string("Resolver: resolved IL2CPP field displacement from field type metadata") +
                   (candidates.size() == 1 ? "." : " (selected first matching value-type field)."));
        return true;
    }

    bool TryFirstPairedValueTypeOffset(const MemoryClient& memory, const ClassMap& classes, std::initializer_list<const char*> ownerNames,
                                       std::uint32_t& target)
    {
        struct ValueField
        {
            std::uint32_t offset = 0;
            std::uint64_t typePointer = 0;
            std::uint64_t typeData = 0;
        };

        std::set<std::uint32_t> candidates;
        std::set<std::uint32_t> declaredOffsets;
        std::unordered_set<std::uint64_t> checkedOwners;
        for (const auto ownerName : ownerNames)
        {
            const auto owners = classes.find(ownerName);
            if (owners == classes.end())
                continue;
            for (const auto rootOwner : owners->second)
            {
                for (const auto owner : ClassHierarchy(memory, rootOwner))
                {
                    if (!checkedOwners.insert(owner).second)
                        continue;
                    std::uint16_t count = 0;
                    std::uint64_t fields = 0;
                    if (!memory.TryRead(owner + ArenaOffsets::Il2CppClass::FieldCount, count, true) || count == 0 || count > 4096 ||
                        !Pointer(memory, owner + ArenaOffsets::Il2CppClass::Fields, fields))
                        continue;
                    std::vector<RawFieldInfo> raw(count);
                    if (!memory.Read(fields, raw.data(), raw.size() * sizeof(RawFieldInfo), true))
                        continue;

                    std::vector<ValueField> values;
                    for (const auto& field : raw)
                    {
                        if (field.offset < 0x8 || field.offset >= 0x4000)
                            continue;
                        declaredOffsets.insert(static_cast<std::uint32_t>(field.offset));
                        if (!Unity::IsValidAddress(field.type))
                            continue;
                        RawIl2CppType type{};
                        if (!memory.TryRead(field.type, type, true) || (type.attributes & 0x10) != 0)
                            continue;
                        values.push_back({static_cast<std::uint32_t>(field.offset), field.type, type.data});
                    }
                    std::sort(values.begin(), values.end(), [](const ValueField& left, const ValueField& right) { return left.offset < right.offset; });
                    for (std::size_t i = 1; i < values.size(); ++i)
                    {
                        const bool sameType = values[i - 1].typePointer == values[i].typePointer ||
                                              (values[i - 1].typeData != 0 && values[i - 1].typeData == values[i].typeData);
                        if (sameType && values[i].offset == values[i - 1].offset + 8)
                            candidates.insert(values[i - 1].offset);
                    }
                }
            }
        }
        if (candidates.empty())
        {
            if (!declaredOffsets.contains(0x20) || !declaredOffsets.contains(0x28))
                return false;
            candidates.insert(0x20);
            Log::Write("Resolver: validated Arena Rotation/TargetBodyRotation field pair at 0x20/0x28 from live FieldInfo layout.");
        }

        target = *candidates.begin();
        std::ostringstream message;
        message << "Resolver: resolved Rotation structurally from adjacent value-type fields at 0x" << std::hex << std::uppercase << target << ".";
        Log::Write(message.str());
        return true;
    }

    bool TryPropertyGetterOffset(const MemoryClient& memory, const ClassMap& classes, std::initializer_list<const char*> classNames,
                                 std::initializer_list<const char*> getterNames, std::uint64_t moduleBase, std::uint64_t moduleSize,
                                 std::uint32_t& target)
    {
        std::unordered_set<std::uint64_t> checked;
        for (const auto className : classNames)
        {
            const auto matches = classes.find(className);
            if (matches == classes.end())
                continue;
            for (const auto rootClass : matches->second)
            {
                for (const auto klass : ClassHierarchy(memory, rootClass))
                {
                    if (!checked.insert(klass).second)
                        continue;
                    const auto methods = ReadMethods(memory, klass, moduleBase, moduleSize);
                    for (const auto getterName : getterNames)
                    {
                        const auto getter = methods.find(getterName);
                        if (getter == methods.end())
                            continue;
                        std::uint32_t resolved = 0;
                        if (!DecodeGetterFieldOffset(memory, moduleBase + getter->second, resolved))
                            continue;
                        target = resolved;
                        Log::Write(std::string("Resolver: resolved ") + className + '.' + getterName + " field displacement from native getter.");
                        return true;
                    }
                }
            }
        }
        return false;
    }

    bool TryField(const std::unordered_map<std::string, std::uint32_t>& fields, std::uint32_t& target, std::initializer_list<const char*> names)
    {
        for (const auto name : names)
        {
            const auto it = fields.find(name);
            if (it == fields.end())
                continue;
            target = it->second;
            return true;
        }
        return false;
    }

    int ResolveManagedOffsets(const MemoryClient& memory, const ClassMap& classes, std::uint64_t moduleBase, std::uint64_t moduleSize)
    {
        int updated = 0;
        int optionalUpdated = 0;
        ArenaOffsets::Special::OpticLayoutResolved = false;
        std::unordered_map<std::uint64_t, std::unordered_map<std::string, std::uint32_t>> fieldCache;
        const auto resolveField = [&](std::initializer_list<const char*> classNames, std::uint32_t& target,
                                      std::initializer_list<const char*> fieldNames, const bool required)
        {
            std::unordered_set<std::uint64_t> checked;
            for (const auto className : classNames)
            {
                const auto matches = classes.find(className);
                if (matches == classes.end())
                    continue;
                for (const auto rootClass : matches->second)
                {
                    for (const auto klass : ClassHierarchy(memory, rootClass))
                    {
                        if (!checked.insert(klass).second)
                            continue;
                        const auto [it, inserted] = fieldCache.try_emplace(klass);
                        if (inserted)
                            it->second = ReadFields(memory, klass);
                        if (TryField(it->second, target, fieldNames))
                        {
                            if (required)
                                ++updated;
                            else
                                ++optionalUpdated;
                            return;
                        }
                    }
                }
            }

            std::ostringstream message;
            message << (required ? "Resolver: missing required IL2CPP field; classes="
                                 : "Resolver: optional IL2CPP field is hidden; retaining guarded ABI fallback; classes=");
            bool first = true;
            for (const auto name : classNames)
            {
                if (!first)
                    message << '|';
                message << name;
                first = false;
            }
            message << " fields=";
            first = true;
            for (const auto name : fieldNames)
            {
                if (!first)
                    message << '|';
                message << name;
                first = false;
            }
            Log::Write(message.str());
        };
        const auto apply = [&](std::initializer_list<const char*> classNames, std::uint32_t& target, std::initializer_list<const char*> fieldNames)
        {
            resolveField(classNames, target, fieldNames, true);
        };
        const auto applyOptional = [&](std::initializer_list<const char*> classNames, std::uint32_t& target, std::initializer_list<const char*> fieldNames)
        {
            resolveField(classNames, target, fieldNames, false);
        };

        apply({"GamePlayerOwner"}, ArenaOffsets::GamePlayerOwner::MyPlayer, {"_myPlayer"});
        apply({"GameWorld"}, ArenaOffsets::ClientLocalGameWorld::RegisteredPlayers, {"RegisteredPlayers", "<RegisteredPlayers>k__BackingField"});
        apply({"GameWorld"}, ArenaOffsets::ClientLocalGameWorld::MainPlayer, {"MainPlayer", "<MainPlayer>k__BackingField"});
        apply({"GameWorld"}, ArenaOffsets::ClientLocalGameWorld::LocationId, {"<LocationId>k__BackingField", "_LocationId_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::ObservedPlayerController,
              {"<ObservedPlayerController>k__BackingField", "_ObservedPlayerController_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::Side, {"<Side>k__BackingField", "_Side_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::IsAI, {"<IsAI>k__BackingField", "_IsAI_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::ProfileId,
              {"<ProfileId>k__BackingField", "_ProfileId_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::NickName,
              {"<NickName>k__BackingField", "_NickName_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::PlayerBody,
              {"<PlayerBody>k__BackingField", "_PlayerBody_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerView", "ObservedPlayerView"}, ArenaOffsets::ObservedPlayerView::PlayerLookRaycastTransform, {"_playerLookRaycastTransform"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerController", "ObservedPlayerController"}, ArenaOffsets::ObservedPlayerController::MovementController,
              {"<MovementController>k__BackingField", "_MovementController_k__BackingField"});
        apply({"EFT.NextObservedPlayer.ObservedPlayerController", "ObservedPlayerController"}, ArenaOffsets::ObservedPlayerController::InventoryController,
              {"<InventoryController>k__BackingField", "_InventoryController_k__BackingField"});
        if (TryPropertyGetterOffset(memory, classes, {"EFT.NextObservedPlayer.ObservedPlayerMovementController", "ObservedPlayerMovementController"},
                                    {"get_ObservedPlayerStateContext"}, moduleBase, moduleSize, ArenaOffsets::ObservedMovementController::StateContext))
            ++updated;
        else
            apply({"EFT.NextObservedPlayer.ObservedPlayerMovementController", "ObservedPlayerMovementController"}, ArenaOffsets::ObservedMovementController::StateContext,
                  {"<ObservedPlayerStateContext>k__BackingField", "_ObservedPlayerStateContext_k__BackingField"});
        if (TryPropertyGetterOffset(memory, classes, {"EFT.NextObservedPlayer.ObservedPlayerStateContext", "ObservedPlayerStateContext"}, {"get_Rotation", "set_Rotation"},
                                    moduleBase, moduleSize, ArenaOffsets::ObservedPlayerStateContext::Rotation) ||
            TryFieldOffsetByClassType(memory, classes, {"EFT.NextObservedPlayer.ObservedPlayerStateContext", "ObservedPlayerStateContext"},
                                      {"UnityEngine.Vector2", "Vector2"}, ArenaOffsets::ObservedPlayerStateContext::Rotation, true) ||
            TryFirstPairedValueTypeOffset(memory, classes, {"EFT.NextObservedPlayer.ObservedPlayerStateContext", "ObservedPlayerStateContext"},
                                          ArenaOffsets::ObservedPlayerStateContext::Rotation))
            ++updated;
        else if (FindClass(classes, {"EFT.NextObservedPlayer.ObservedPlayerStateContext", "ObservedPlayerStateContext"}))
        {
            ArenaOffsets::ObservedPlayerStateContext::Rotation = 0x20;
            ++updated;
            Log::Write("Resolver: ObservedPlayerStateContext.Rotation metadata is obscured; using verified Arena ABI fallback 0x20.");
        }
        else
            apply({"EFT.NextObservedPlayer.ObservedPlayerStateContext", "ObservedPlayerStateContext"}, ArenaOffsets::ObservedPlayerStateContext::Rotation,
                  {"<Rotation>k__BackingField", "_Rotation_k__BackingField"});
        apply({"EFT.InventoryLogic.InventoryController", "InventoryController"}, ArenaOffsets::InventoryController::Inventory,
              {"<Inventory>k__BackingField", "_Inventory_k__BackingField"});
        apply({"EFT.InventoryLogic.Inventory", "Inventory"}, ArenaOffsets::Inventory::Equipment, {"Equipment"});
        apply({"EFT.InventoryLogic.CompoundItem", "CompoundItem"}, ArenaOffsets::CompoundItem::Slots, {"Slots"});
        apply({"EFT.InventoryLogic.Slot", "Slot"}, ArenaOffsets::Slot::ContainedItem, {"<ContainedItem>k__BackingField", "_ContainedItem_k__BackingField"});
        apply({"EFT.InventoryLogic.Slot", "Slot"}, ArenaOffsets::Slot::Id, {"<ID>k__BackingField", "_ID_k__BackingField"});
        apply({"EFT.InventoryLogic.Item", "Item"}, ArenaOffsets::LootItem::Template, {"<Template>k__BackingField", "_Template_k__BackingField"});
        apply({"EFT.InventoryLogic.ItemTemplate", "ItemTemplate"}, ArenaOffsets::ItemTemplate::Id, {"<_id>k__BackingField", "__id_k__BackingField"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::GameWorld, {"GameWorld", "<GameWorld>k__BackingField"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::MovementContext, {"<MovementContext>k__BackingField", "_MovementContext_k__BackingField"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::PlayerLookRaycastTransform, {"_playerLookRaycastTransform"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::InventoryController, {"_inventoryController", "<_inventoryController>k__BackingField"});
        if (TryPropertyGetterOffset(memory, classes, {"EFT.Player", "Player"}, {"get_ProceduralWeaponAnimation", "set_ProceduralWeaponAnimation"}, moduleBase,
                                    moduleSize, ArenaOffsets::Player::ProceduralWeaponAnimation) ||
            TryFieldOffsetByClassType(memory, classes, {"EFT.Player", "Player"}, {"EFT.Animations.ProceduralWeaponAnimation", "ProceduralWeaponAnimation"},
                                      ArenaOffsets::Player::ProceduralWeaponAnimation))
            ++updated;
        else
            apply({"EFT.Player", "Player"}, ArenaOffsets::Player::ProceduralWeaponAnimation,
                  {"<ProceduralWeaponAnimation>k__BackingField", "_ProceduralWeaponAnimation_k__BackingField", "ProceduralWeaponAnimation", "_proceduralWeaponAnimation"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::HandsController, {"_handsController", "<HandsController>k__BackingField", "_HandsController_k__BackingField"});
        apply({"EFT.Player", "Player"}, ArenaOffsets::Player::PlayerBones, {"<PlayerBones>k__BackingField", "_PlayerBones_k__BackingField", "PlayerBones"});
        apply({"EFT.Player.FirearmController", "EFT.FirearmController", "FirearmController"}, ArenaOffsets::FirearmController::Firearms, {"Firearms", "_firearms"});
        apply({"EFT.Player.FirearmController", "EFT.FirearmController", "FirearmController"}, ArenaOffsets::FirearmController::GunBaseTransform,
              {"GunBaseTransform", "<GunBaseTransform>k__BackingField"});
        apply({"EFT.Player.FirearmController", "EFT.FirearmController", "FirearmController"}, ArenaOffsets::FirearmController::Fireport, {"Fireport", "<Fireport>k__BackingField"});
        apply({"EFT.Firearms", "Firearms"}, ArenaOffsets::Firearms::Fireport, {"_fireport", "Fireport", "<Fireport>k__BackingField"});
        apply({"EFT.BifacialTransform", "BifacialTransform"}, ArenaOffsets::BifacialTransform::Original, {"Original", "<Original>k__BackingField"});
        apply({"EFT.PlayerBones", "PlayerBones"}, ArenaOffsets::PlayerBones::Fireport, {"Fireport", "<Fireport>k__BackingField"});
        apply({"EFT.Animations.ProceduralWeaponAnimation", "ProceduralWeaponAnimation"}, ArenaOffsets::ProceduralWeaponAnimation::HandsContainer,
              {"HandsContainer", "<HandsContainer>k__BackingField"});
        apply({"EFT.Animations.ProceduralWeaponAnimation", "ProceduralWeaponAnimation"}, ArenaOffsets::ProceduralWeaponAnimation::IsAiming,
              {"_isAiming", "IsAiming", "<IsAiming>k__BackingField"});
        apply({"EFT.Animations.ProceduralWeaponAnimation", "ProceduralWeaponAnimation"}, ArenaOffsets::ProceduralWeaponAnimation::Optics,
              {"_optics", "Optics", "<Optics>k__BackingField"});
        applyOptional({"SightNBone", "EFT.Animations.SightNBone"}, ArenaOffsets::SightNBone::Mod, {"Mod", "<Mod>k__BackingField"});
        applyOptional({"SightNBone", "EFT.Animations.SightNBone"}, ArenaOffsets::SightNBone::Bone, {"Bone", "<Bone>k__BackingField"});
        applyOptional({"EFT.InventoryLogic.SightComponent", "SightComponent"}, ArenaOffsets::SightComponent::Template,
                      {"_template", "Template", "<Template>k__BackingField"});
        applyOptional({"EFT.InventoryLogic.SightComponent", "SightComponent"}, ArenaOffsets::SightComponent::ScopeSelectedModes,
                      {"ScopesSelectedModes", "ScopeSelectedModes", "<ScopesSelectedModes>k__BackingField"});
        applyOptional({"EFT.InventoryLogic.SightComponent", "SightComponent"}, ArenaOffsets::SightComponent::SelectedScope,
                      {"SelectedScope", "<SelectedScope>k__BackingField"});
        applyOptional({"EFT.InventoryLogic.SightComponent", "SightComponent"}, ArenaOffsets::SightComponent::ScopeZoomValue,
                      {"ScopeZoomValue", "<ScopeZoomValue>k__BackingField"});
        applyOptional({"EFT.InventoryLogic.SightModTemplate", "SightModTemplate", "SightInterface"}, ArenaOffsets::SightInterface::Zooms,
                      {"Zooms", "<Zooms>k__BackingField"});
        apply({"EFT.Animations.PlayerSpring", "PlayerSpring"}, ArenaOffsets::PlayerSpring::Fireport, {"Fireport", "<Fireport>k__BackingField"});
        apply({"EFT.MovementContext", "MovementContext"}, ArenaOffsets::MovementContext::Rotation, {"_rotation"});
        apply({"EFT.PlayerBody", "PlayerBody"}, ArenaOffsets::PlayerBody::SkeletonRootJoint, {"SkeletonRootJoint", "<SkeletonRootJoint>k__BackingField"});
        apply({"Diz.Skinning.Skeleton", "Skeleton"}, ArenaOffsets::DizSkinningSkeleton::Values, {"<_values>k__BackingField", "_values"});
        apply({"EFT.CameraControl.OpticCameraManager", "OpticCameraManager"}, ArenaOffsets::OpticCameraManager::Camera, {"<Camera>k__BackingField", "_Camera_k__BackingField"});
        apply({"EFT.CameraControl.OpticCameraManager", "OpticCameraManager"}, ArenaOffsets::OpticCameraManager::CurrentOpticSight,
              {"<CurrentOpticSight>k__BackingField", "_CurrentOpticSight_k__BackingField", "CurrentOpticSight"});
        applyOptional({"EFT.CameraControl.OpticSight", "OpticSight"}, ArenaOffsets::OpticSight::ScopeTransform,
                      {"ScopeTransform", "<ScopeTransform>k__BackingField"});
        apply({"EFT.CameraControl.CameraManager", "CameraManager"}, ArenaOffsets::CameraManager::OpticCameraManager,
              {"<OpticCameraManager>k__BackingField", "_OpticCameraManager_k__BackingField"});
        apply({"EFT.CameraControl.CameraManager", "CameraManager"}, ArenaOffsets::CameraManager::Camera, {"<Camera>k__BackingField", "_Camera_k__BackingField"});

        std::unordered_set<std::uint64_t> cameraManagers;
        for (const auto className : {"EFT.CameraControl.CameraManager", "CameraManager"})
        {
            const auto matches = classes.find(className);
            if (matches == classes.end())
                continue;
            for (const auto cameraManager : matches->second)
            {
                if (!cameraManagers.insert(cameraManager).second)
                    continue;
                const auto methods = ReadMethods(memory, cameraManager, moduleBase, moduleSize);
                const auto instance = methods.find("get_Instance");
                if (instance == methods.end())
                    continue;
                ArenaOffsets::CameraManager::ClassAddress = cameraManager;
                ArenaOffsets::CameraManager::GetInstanceRva = instance->second;
                ArenaOffsets::Special::OpticLayoutResolved = optionalUpdated == 8;
                Log::Write(ArenaOffsets::Special::OpticLayoutResolved
                               ? "Resolver: all 8 ADS sight-layout fields resolved from IL2CPP metadata."
                               : "Resolver: ADS sight layout is using one or more guarded ABI fallbacks.");
                ++updated;
                return updated;
            }
        }
        ArenaOffsets::Special::OpticLayoutResolved = optionalUpdated == 8;
        Log::Write("Resolver: missing IL2CPP method CameraManager.get_Instance.");
        return updated;
    }

    struct CameraContainerLayout
    {
        std::uint32_t items = 0;
        std::uint32_t count = 0;
        std::uint32_t capacity = 0;
    };

    struct CameraContainerValidation
    {
        CameraContainerLayout layout;
        std::vector<std::uint64_t> cameras;
    };

    struct AllCamerasResult
    {
        std::uint32_t rva = 0;
        CameraContainerValidation validation;
        std::string method;
    };

    std::optional<CameraContainerValidation> ValidateAllCameras(const MemoryClient& memory, std::uint64_t slot)
    {
        std::uint64_t container = 0;
        if (!Pointer(memory, slot, container))
            return std::nullopt;

        constexpr std::array<CameraContainerLayout, 2> layouts = {{{0x0, 0x8, 0x0}, {0x0, 0x10, 0x18}}};
        for (const auto& layout : layouts)
        {
            std::uint64_t items = 0, capacity = 0;
            std::uint32_t count = 0;
            if (!Pointer(memory, container + layout.items, items) || !memory.TryRead(container + layout.count, count, true) || count == 0 || count > 4096)
                continue;
            if (layout.capacity && (!memory.TryRead(container + layout.capacity, capacity, true) || capacity < count || capacity > 4096 * 16))
                continue;

            CameraContainerValidation validation;
            validation.layout = layout;
            const auto sampleCount = (std::min)(count, 32u);
            for (std::uint32_t index = 0; index < sampleCount; ++index)
            {
                std::uint64_t camera = 0;
                if (Pointer(memory, items + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), camera))
                    validation.cameras.push_back(camera);
            }
            if (!validation.cameras.empty())
                return validation;
        }
        return std::nullopt;
    }

    std::optional<AllCamerasResult> ResolveAllCameras(const MemoryClient& memory, std::uint64_t base, std::uint64_t size)
    {
        struct Signature
        {
            const char* name;
            const char* bytes;
        };
        constexpr Signature signatures[] = {
            {"iterator", "4C 8B 05 ? ? ? ? 33 D2 49 8B 48 10 48 85 C9 74 ? 4D 8B 08"},
            {"indexed lookup", "48 8B 05 ? ? ? ? 48 8B 38 48 8B 3C 3E 8B 87 74 03 00 00"},
            {"count check", "48 8B 05 ? ? ? ? 49 C7 C6 FF FF FF FF 8B 48 10 85 C9 0F 84 ? ? ? ?"},
            {"rbx iterator", "48 8B 1D ? ? ? ? 48 8B 73 ? 48 8B 43 ? 48 FF C6"}
        };

        struct Candidate
        {
            std::set<std::string> families;
            std::optional<CameraContainerValidation> validation;
        };
        std::map<std::uint32_t, Candidate> candidates;
        for (const auto& signature : signatures)
        {
            for (const auto match : memory.FindSignatures(TargetProfile::UnityPlayerModule, signature.bytes, 64))
            {
                const auto rva = DecodeRipRelativeRva(memory, match, 3, 7, base, size);
                if (rva && rva <= UINT32_MAX)
                    candidates[static_cast<std::uint32_t>(rva)].families.insert(signature.name);
            }
        }

        std::uint32_t bestRva = 0;
        Candidate* best = nullptr;
        bool ambiguous = false;
        for (auto& [rva, candidate] : candidates)
        {
            candidate.validation = ValidateAllCameras(memory, base + rva);
            if (!candidate.validation)
                continue;
            if (!best || candidate.families.size() > best->families.size())
            {
                bestRva = rva;
                best = &candidate;
                ambiguous = false;
            }
            else if (candidate.families.size() == best->families.size())
                ambiguous = true;
        }
        if (!best || ambiguous)
            return std::nullopt;

        return AllCamerasResult{bestRva, *best->validation, *best->families.begin() + " signature + live camera-list validation"};
    }

    bool ValidMatrixAddress(const MemoryClient& memory, std::uint64_t address)
    {
        Unity::Matrix4x4 matrix{};
        if (!Unity::IsValidAddress(address) || !memory.TryRead(address, matrix, true))
            return false;
        for (const auto& row : matrix.m)
            for (const auto value : row)
            {
                if (!std::isfinite(value) || std::fabs(value) > 1.0e6f)
                    return false;
            }

        if (std::fabs(matrix.m[0][3]) > 0.001f || std::fabs(matrix.m[1][3]) > 0.001f ||
            std::fabs(matrix.m[2][3]) > 0.001f || std::fabs(matrix.m[3][3] - 1.0f) > 0.001f)
            return false;

        const auto length = [](const float x, const float y, const float z) { return std::sqrt(x * x + y * y + z * z); };
        const auto dot = [](const float ax, const float ay, const float az, const float bx, const float by, const float bz) { return ax * bx + ay * by + az * bz; };
        const float rightLength = length(matrix.m[0][0], matrix.m[1][0], matrix.m[2][0]);
        const float upLength = length(matrix.m[0][1], matrix.m[1][1], matrix.m[2][1]);
        const float forwardLength = length(matrix.m[0][2], matrix.m[1][2], matrix.m[2][2]);
        if (rightLength < 0.5f || rightLength > 1.5f || upLength < 0.5f || upLength > 1.5f || forwardLength < 0.5f || forwardLength > 1.5f)
            return false;
        constexpr float maximumDot = 0.2f;
        return std::fabs(dot(matrix.m[0][0], matrix.m[1][0], matrix.m[2][0], matrix.m[0][1], matrix.m[1][1], matrix.m[2][1]) /
                         (rightLength * upLength)) < maximumDot &&
               std::fabs(dot(matrix.m[0][0], matrix.m[1][0], matrix.m[2][0], matrix.m[0][2], matrix.m[1][2], matrix.m[2][2]) /
                         (rightLength * forwardLength)) < maximumDot &&
               std::fabs(dot(matrix.m[0][1], matrix.m[1][1], matrix.m[2][1], matrix.m[0][2], matrix.m[1][2], matrix.m[2][2]) /
                         (upLength * forwardLength)) < maximumDot;
    }

    bool ValidViewProjectionAddress(const MemoryClient& memory, std::uint64_t address)
    {
        Unity::Matrix4x4 matrix{};
        if (!Unity::IsValidAddress(address) || !memory.TryRead(address, matrix, true))
            return false;
        std::array<bool, 4> columns{}, rows{};
        for (std::size_t column = 0; column < 4; ++column)
            for (std::size_t row = 0; row < 4; ++row)
            {
                const float value = matrix.m[column][row];
                if (!std::isfinite(value) || std::fabs(value) > 100000.0f)
                    return false;
                if (std::fabs(value) > 0.00001f)
                {
                    columns[column] = true;
                    rows[row] = true;
                }
            }
        if (!std::all_of(columns.begin(), columns.end(), [](const bool populated) { return populated; }) ||
            !std::all_of(rows.begin(), rows.end(), [](const bool populated) { return populated; }))
            return false;

        const auto length = [](const float x, const float y, const float z) { return std::sqrt(x * x + y * y + z * z); };
        const float xx = matrix.m[0][0], xy = matrix.m[1][0], xz = matrix.m[2][0];
        const float yx = matrix.m[0][1], yy = matrix.m[1][1], yz = matrix.m[2][1];
        const float wx = matrix.m[0][3], wy = matrix.m[1][3], wz = matrix.m[2][3];
        const float xLength = length(xx, xy, xz), yLength = length(yx, yy, yz), wLength = length(wx, wy, wz);
        if (xLength <= 0.00001f || yLength <= 0.00001f || wLength <= 0.00001f)
            return false;
        const float crossX = xy * yz - xz * yy;
        const float crossY = xz * yx - xx * yz;
        const float crossZ = xx * yy - xy * yx;
        const float volume = std::fabs(crossX * wx + crossY * wy + crossZ * wz) / (xLength * yLength * wLength);
        return std::isfinite(volume) && volume > 0.0001f;
    }

    bool ValidMatrix(const MemoryClient& memory, std::uint64_t camera, std::uint32_t offset)
    {
        return ValidMatrixAddress(memory, camera + offset);
    }

    std::string MatrixKind(const MemoryClient& memory, std::uint64_t address)
    {
        if (ValidViewProjectionAddress(memory, address))
            return "view-projection";
        if (ValidMatrixAddress(memory, address))
            return "view";
        return "none";
    }

    std::string FindCameraName(const MemoryClient& memory, std::uint64_t camera, std::uint32_t& objectOffset, std::uint32_t& nameOffset)
    {
        constexpr std::size_t pointerCount = 0x100 / sizeof(std::uint64_t);
        std::array<std::uint64_t, pointerCount> cameraFields{};
        if (!memory.Read(camera, cameraFields.data(), sizeof(cameraFields), true))
            return {};
        for (std::size_t objectIndex = 2; objectIndex < cameraFields.size(); ++objectIndex)
        {
            const auto gameObject = cameraFields[objectIndex];
            if (!Unity::IsValidAddress(gameObject) || gameObject == camera)
                continue;
            std::array<std::uint64_t, pointerCount> objectFields{};
            if (!memory.Read(gameObject, objectFields.data(), sizeof(objectFields), true))
                continue;
            for (std::size_t nameIndex = 2; nameIndex < objectFields.size(); ++nameIndex)
            {
                std::string name;
                if (!ReadCString(memory, objectFields[nameIndex], name) || name.find("Camera") == std::string::npos)
                    continue;
                objectOffset = static_cast<std::uint32_t>(objectIndex * sizeof(std::uint64_t));
                nameOffset = static_cast<std::uint32_t>(nameIndex * sizeof(std::uint64_t));
                return name;
            }
        }
        return {};
    }

    void LogCameraListDiagnostics(const MemoryClient& memory, const AllCamerasResult& result)
    {
        std::uint64_t fingerprint = result.rva;
        for (const auto camera : result.validation.cameras)
            fingerprint ^= camera + 0x9E3779B97F4A7C15ULL + (fingerprint << 6) + (fingerprint >> 2);
        const auto now = std::chrono::steady_clock::now();
        if (fingerprint == lastCameraDiagnosticsFingerprint && lastCameraDiagnosticsTime != std::chrono::steady_clock::time_point{} &&
            now - lastCameraDiagnosticsTime < std::chrono::seconds(30))
            return;
        lastCameraDiagnosticsFingerprint = fingerprint;
        lastCameraDiagnosticsTime = now;

        std::ostringstream header;
        header << "Resolver: AllCameras dump RVA=0x" << std::hex << std::uppercase << result.rva << " layout[items=0x" << result.validation.layout.items
               << ", count=0x" << result.validation.layout.count << ", capacity=0x" << result.validation.layout.capacity << "] sampled=" << std::dec
               << result.validation.cameras.size() << ".";
        Log::Write(header.str());

        const std::array<std::uint32_t, 9> matrixOffsets = {UnityOffsets::Camera::ViewMatrix, 0x80u, 0x88u, 0xA8u, 0xC0u, 0xC8u, 0x100u, 0x108u, 0x128u};
        for (std::size_t index = 0; index < result.validation.cameras.size(); ++index)
        {
            const auto camera = result.validation.cameras[index];
            std::uint32_t objectOffset = 0, nameOffset = 0;
            const auto name = FindCameraName(memory, camera, objectOffset, nameOffset);

            std::uint64_t gameObject58 = 0, gameObject80 = 0, componentData = 0, matrixBase = 0;
            Pointer(memory, camera + 0x58, gameObject58);
            Pointer(memory, camera + 0x80, gameObject80);
            if (Unity::IsValidAddress(gameObject58) && Pointer(memory, gameObject58 + 0x58, componentData))
                Pointer(memory, componentData + 0x18, matrixBase);

            float fov = 0.0f, aspect = 0.0f, fov180 = 0.0f, aspect518 = 0.0f;
            memory.TryRead(camera + UnityOffsets::Camera::Fov, fov, true);
            memory.TryRead(camera + UnityOffsets::Camera::AspectRatio, aspect, true);
            memory.TryRead(camera + 0x180, fov180, true);
            memory.TryRead(camera + 0x518, aspect518, true);

            std::ostringstream line;
            line << "Resolver: camera[" << index << "]=0x" << std::hex << std::uppercase << camera << " name=" << (name.empty() ? "<unresolved>" : name);
            if (!name.empty())
                line << " path[object=0x" << objectOffset << ", name=0x" << nameOffset << "]";
            line << " pointers[+58=0x" << gameObject58 << ", +80=0x" << gameObject80 << ", component=0x" << componentData << ", matrixBase=0x" << matrixBase << "]";
            line << std::dec << " values[fov@resolved=" << fov << ", fov@180=" << fov180 << ", aspect@resolved=" << aspect << ", aspect@518=" << aspect518 << "]";
            line << " matrices{";
            std::set<std::uint32_t> emitted;
            for (const auto offset : matrixOffsets)
            {
                if (!emitted.insert(offset).second)
                    continue;
                line << " direct+0x" << std::hex << offset << "=" << MatrixKind(memory, camera + offset);
                if (Unity::IsValidAddress(matrixBase))
                    line << "/indirect=" << MatrixKind(memory, matrixBase + offset);
                line << ";";
            }
            line << "}.";
            Log::Write(line.str());
        }

        struct MatrixCandidate
        {
            std::uint32_t offset{};
            std::size_t viewCount{};
            std::size_t viewProjectionCount{};
        };
        std::vector<MatrixCandidate> candidates;
        for (std::uint32_t offset = 0x40; offset <= 0x700; offset += sizeof(std::uint64_t))
        {
            MatrixCandidate candidate{offset};
            for (const auto camera : result.validation.cameras)
            {
                if (ValidViewProjectionAddress(memory, camera + offset))
                    ++candidate.viewProjectionCount;
                else if (ValidMatrixAddress(memory, camera + offset))
                    ++candidate.viewCount;
            }
            if (candidate.viewCount + candidate.viewProjectionCount >= 2)
                candidates.push_back(candidate);
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right)
        {
            return left.viewCount + left.viewProjectionCount > right.viewCount + right.viewProjectionCount;
        });
        std::ostringstream scan;
        scan << "Resolver: camera matrix scan candidates";
        const auto reported = (std::min)(candidates.size(), std::size_t{24});
        for (std::size_t index = 0; index < reported; ++index)
            scan << " [0x" << std::hex << std::uppercase << candidates[index].offset << std::dec << ": view=" << candidates[index].viewCount
                 << ", view-projection=" << candidates[index].viewProjectionCount << "]";
        if (candidates.empty())
            scan << " <none>";
        scan << ".";
        Log::Write(scan.str());
    }

    bool ValidFloat(const MemoryClient& memory, std::uint64_t camera, std::uint32_t offset, float minimum, float maximum)
    {
        float value = 0.0f;
        return memory.TryRead(camera + offset, value, true) && std::isfinite(value) && value > minimum && value < maximum;
    }

    struct MemberPattern
    {
        const char* name;
        const char* bytes;
        std::uint32_t valueOffset;
        bool callTarget;
        std::uint32_t targetValueOffset;
    };

    std::optional<std::uint32_t> ResolveCameraMember(const MemoryClient& memory, std::uint64_t moduleBase, std::uint64_t moduleSize,
                                                      const std::vector<std::uint64_t>& cameras, std::initializer_list<MemberPattern> patterns,
                                                      const std::function<bool(std::uint64_t, std::uint32_t)>& validator)
    {
        struct Candidate
        {
            std::size_t matches = 0;
            std::set<std::string> families;
        };
        std::map<std::uint32_t, Candidate> candidates;
        for (const auto& pattern : patterns)
        {
            for (const auto match : memory.FindSignatures(TargetProfile::UnityPlayerModule, pattern.bytes, 64))
            {
                std::uint64_t source = match;
                std::uint32_t valueOffset = pattern.valueOffset;
                if (pattern.callTarget)
                {
                    std::int32_t relative = 0;
                    if (!memory.TryRead(match + pattern.valueOffset + 1, relative, true))
                        continue;
                    source = static_cast<std::uint64_t>(static_cast<std::int64_t>(match + pattern.valueOffset + 5) + relative);
                    valueOffset = pattern.targetValueOffset;
                    if (source < moduleBase || source - moduleBase >= moduleSize)
                        continue;
                }

                std::uint32_t value = 0;
                if (!memory.TryRead(source + valueOffset, value, true) || value < 0x10 || value >= 0x1000)
                    continue;
                if (std::none_of(cameras.begin(), cameras.end(), [&](const auto camera) { return validator(camera, value); }))
                    continue;
                auto& candidate = candidates[value];
                ++candidate.matches;
                candidate.families.insert(pattern.name);
            }
        }
        if (candidates.empty())
            return std::nullopt;

        const auto score = [](const auto& candidate) { return candidate.second.families.size() * 100 + candidate.second.matches; };
        const auto best = std::max_element(candidates.begin(), candidates.end(), [&](const auto& left, const auto& right) { return score(left) < score(right); });
        const auto bestScore = score(*best);
        if (std::count_if(candidates.begin(), candidates.end(), [&](const auto& candidate) { return score(candidate) == bestScore; }) != 1)
            return std::nullopt;
        return best->first;
    }

    bool ResolveUnityOffsetsImpl(const MemoryClient& memory)
    {
        std::uint64_t base = 0, size = 0;
        if (!memory.ModuleInfo(TargetProfile::UnityPlayerModule, base, size))
        {
            Log::Write("Resolver: UnityPlayer.dll is unavailable.");
            return false;
        }

        const auto allCameras = ResolveAllCameras(memory, base, size);
        if (!allCameras)
        {
            Log::Write("Resolver: AllCameras was not uniquely resolved and live-validated; existing Unity offsets were kept.");
            return false;
        }

        const auto& cameras = allCameras->validation.cameras;
        auto view = ResolveCameraMember(memory, base, size, cameras,
            {{"view-matrix getter", "E8 ? ? ? ? 48 3B 58 ? 0F 83 ? ? ? ? ? ? ? 48 8D 0C 5D ? ? ? ? 48 03 CB ? ? ? ? E8 ? ? ? ? 4C 8B C7 49 FF C0 ? ? ? ? ? 75", 0, true, 3}},
            [&](const auto camera, const auto offset) { return ValidMatrix(memory, camera, offset); });
        auto fov = ResolveCameraMember(memory, base, size, cameras,
            {{"FOV getter", "83 B9 ? ? ? ? 02 75 ? F3 0F 10 81 ? ? ? ? C3 F3 0F 10 81 ? ? ? ? C3", 22, false, 0}},
            [&](const auto camera, const auto offset) { return ValidFloat(memory, camera, offset, 1.0f, 180.0f); });
        auto aspect = ResolveCameraMember(memory, base, size, cameras,
            {{"aspect getter", "E8 ? ? ? ? F3 44 0F 59 05 ? ? ? ? F3 0F 59 C6", 0, true, 4},
             {"aspect store", "F3 0F 11 8B ? ? ? ? 83 BB ? ? ? ? 02 66 C7 83 ? ? ? ? 01 01", 4, false, 0}},
            [&](const auto camera, const auto offset) { return ValidFloat(memory, camera, offset, 0.1f, 5.0f); });

        std::vector<std::string> validatedFallbacks;
        const auto fallbackLabel = [](const char* name, const std::uint32_t offset)
        {
            std::ostringstream text;
            text << name << "=0x" << std::hex << std::uppercase << offset;
            return text.str();
        };
        if (!view)
            for (const auto candidate : {0x90u, 0x80u, UnityOffsets::Camera::ViewMatrix, 0x88u, 0xA8u, 0x128u, 0x130u})
                if (std::any_of(cameras.begin(), cameras.end(), [&](const auto camera) { return ValidMatrix(memory, camera, candidate); }))
                {
                    view = candidate;
                    validatedFallbacks.push_back(fallbackLabel("ViewMatrix", candidate));
                    break;
                }
        if (!fov)
            for (const auto candidate : {UnityOffsets::Camera::Fov, 0x180u, 0x1A8u})
                if (std::any_of(cameras.begin(), cameras.end(), [&](const auto camera) { return ValidFloat(memory, camera, candidate, 1.0f, 180.0f); }))
                {
                    fov = candidate;
                    validatedFallbacks.push_back(fallbackLabel("FOV", candidate));
                    break;
                }
        if (!aspect)
            for (const auto candidate : {UnityOffsets::Camera::AspectRatio, 0x518u, 0x4F0u, 0x4F8u})
                if (std::any_of(cameras.begin(), cameras.end(), [&](const auto camera) { return ValidFloat(memory, camera, candidate, 0.1f, 5.0f); }))
                {
                    aspect = candidate;
                    validatedFallbacks.push_back(fallbackLabel("AspectRatio", candidate));
                    break;
                }

        UnityOffsets::AllCamerasRva = allCameras->rva;
        UnityOffsets::AllCameras::Items = allCameras->validation.layout.items;
        UnityOffsets::AllCameras::Count = allCameras->validation.layout.count;
        UnityOffsets::AllCameras::Capacity = allCameras->validation.layout.capacity;
        if (view)
            UnityOffsets::Camera::ViewMatrix = *view;
        if (fov)
            UnityOffsets::Camera::Fov = *fov;
        if (aspect)
            UnityOffsets::Camera::AspectRatio = *aspect;
        // Aspect is optional. Arena builds do not consistently expose it as a
        // native Camera field, and projection uses the configured viewport's
        // width/height ratio when the camera is sampled.
        if (!view || !fov)
        {
            std::string missing;
            if (!view) missing += "ViewMatrix";
            if (!fov) missing += (missing.empty() ? "" : ", ") + std::string("FOV");
            LogCameraListDiagnostics(memory, *allCameras);
            Log::Write("Resolver: AllCameras was live-validated and applied, but camera members remain unresolved (" + missing + ").");
            return false;
        }
        UnityOffsets::RuntimeValidated = true;

        std::ostringstream message;
        message << "Resolver: Unity offsets live-validated: AllCameras RVA 0x" << std::hex << std::uppercase << allCameras->rva << " (items +0x"
                << allCameras->validation.layout.items << ", count +0x" << allCameras->validation.layout.count;
        if (allCameras->validation.layout.capacity)
            message << ", capacity +0x" << allCameras->validation.layout.capacity;
        message << "), Camera[view=0x" << *view << ", fov=0x" << *fov;
        if (aspect)
            message << ", aspect=0x" << *aspect;
        else
            message << ", aspect=viewport";
        message << "].";
        if (!validatedFallbacks.empty())
        {
            message << " Live-validated existing Arena fallback(s): ";
            for (std::size_t index = 0; index < validatedFallbacks.size(); ++index)
                message << (index ? ", " : "") << validatedFallbacks[index];
            message << ".";
        }
        Log::Write(message.str());
        return true;
    }

    bool ResolveNativeUnityOffsetsImpl(const MemoryClient& memory, std::string& error)
    {
        Log::Write("Resolver: scanning Arena Unity version and GameObjectManager; selecting the fingerprinted Arena transform ABI.");
        ArenaUnityLayout layout;
        if (!ArenaUnityResolver::Resolve(memory, layout, error))
            return false;

        UnityOffsets::Version = layout.version;
        UnityOffsets::GameObjectManagerRva = layout.gameObjectManagerRva;
        UnityOffsets::GameObjectManager::LastActiveNode = layout.gameObjectManagerLastActiveNode;
        UnityOffsets::GameObjectManager::ActiveNodes = layout.gameObjectManagerActiveNodes;
        UnityOffsets::LinkedListNode::Previous = layout.linkedListPrevious;
        UnityOffsets::LinkedListNode::Next = layout.linkedListNext;
        UnityOffsets::LinkedListNode::ThisObject = layout.linkedListThisObject;
        UnityOffsets::GameObject::ObjectClass = layout.gameObjectObjectClass;
        UnityOffsets::GameObject::Components = layout.gameObjectComponents;
        UnityOffsets::GameObject::Name = layout.gameObjectName;
        UnityOffsets::Component::ObjectClass = layout.componentObjectClass;
        UnityOffsets::Component::GameObject = layout.componentGameObject;
        UnityOffsets::ComponentArray::Size = layout.componentArraySize;
        UnityOffsets::ComponentArray::Capacity = layout.componentArrayCapacity;
        UnityOffsets::ComponentArray::EntryComponent = layout.componentArrayEntryComponent;
        UnityOffsets::ComponentArray::EntryStride = layout.componentArrayEntryStride;
        UnityOffsets::Transform::ManagedNativePointer = layout.managedNativePointer;
        UnityOffsets::Transform::ObjectClassInternal = layout.objectClassTransformInternal;
        UnityOffsets::TransformAccess::Hierarchy = layout.transformAccessHierarchy;
        UnityOffsets::TransformAccess::Index = layout.transformAccessIndex;
        UnityOffsets::TransformHierarchy::Vertices = layout.transformHierarchyVertices;
        UnityOffsets::TransformHierarchy::Indices = layout.transformHierarchyIndices;
        UnityOffsets::TransformHierarchy::WorldPosition = layout.transformHierarchyWorldPosition;
        UnityOffsets::TransformHierarchy::WorldRotation = layout.transformHierarchyWorldRotation;
        UnityOffsets::GoObjectClass = layout.componentGameObject;
        UnityOffsets::GoName = layout.gameObjectName;
        UnityOffsets::NativeLayoutValidated = true;

        std::ostringstream message;
        message << "Resolver: Arena native Unity profile selected for " << layout.version
                << ": GOM RVA=0x" << std::hex << std::uppercase << layout.gameObjectManagerRva
                << ", TransformAccess[h=0x" << layout.transformAccessHierarchy << ", i=0x" << layout.transformAccessIndex
                << "], TransformHierarchy[v=0x" << layout.transformHierarchyVertices << ", parents=0x" << layout.transformHierarchyIndices
                << ", world=0x" << layout.transformHierarchyWorldPosition << "].";
        Log::Write(message.str());
        error.clear();
        return true;
    }
} // namespace

bool RuntimeResolver::ResolveUnityOffsets(const MemoryClient& memory)
{
    return ResolveUnityOffsetsImpl(memory);
}

bool RuntimeResolver::Initialize(MemoryClient& memory, std::string& error, const ProgressCallback& progress)
{
    const auto report = [&](const int current, const std::string_view stage)
    {
        if (progress)
            progress(current, 6, stage);
    };
    report(1, "scanning TypeInfoTable");
    std::uint64_t gameAssembly = 0, gameAssemblySize = 0;
    if (!memory.ModuleInfo(TargetProfile::GameAssemblyModule, gameAssembly, gameAssemblySize))
    {
        error = "GameAssembly.dll is unavailable.";
        return false;
    }
    if (!ResolveTypeInfoTable(memory, gameAssembly, gameAssemblySize))
    {
        error = "TypeInfoTable signature resolution failed.";
        return false;
    }

    report(2, "reading IL2CPP classes");
    std::uint64_t table = 0;
    if (!Pointer(memory, gameAssembly + ArenaOffsets::Special::TypeInfoTableRva, table))
    {
        error = "The resolved TypeInfoTable pointer is not ready.";
        return false;
    }
    const auto classes = ReadTargetClasses(memory, table);
    if (!FindClass(classes, {"GamePlayerOwner"}) || !FindClass(classes, {"GameWorld"}))
    {
        error = "Required IL2CPP classes (GamePlayerOwner/GameWorld) were not found.";
        return false;
    }

    constexpr int RequiredManagedOffsetCount = 47;
    report(3, "resolving 47 required IL2CPP fields and 8 guarded sight-layout fields");
    const int updated = ResolveManagedOffsets(memory, classes, gameAssembly, gameAssemblySize);
    if (updated != RequiredManagedOffsetCount)
    {
        error = "Arena IL2CPP offset pass resolved " + std::to_string(updated) + " of " +
                std::to_string(RequiredManagedOffsetCount) + " required values; no offset file was saved.";
        return false;
    }
    UnityOffsets::RuntimeValidated = false;
    UnityOffsets::NativeLayoutValidated = false;
    UnityOffsets::Version.clear();
    lastCameraDiagnosticsFingerprint = 0;
    lastCameraDiagnosticsTime = {};
    report(4, "resolving cameras and projection");
    if (!RuntimeResolver::ResolveUnityOffsets(memory))
    {
        error = "Arena camera/AllCameras offsets were not fully resolved.";
        return false;
    }
    report(5, "resolving Unity identity and GOM");
    if (!ResolveNativeUnityOffsetsImpl(memory, error))
        return false;
    report(6, "resolver complete");
    Log::Write("Resolver: live IL2CPP pass updated " + std::to_string(updated) + " offsets.");
    error.clear();
    return true;
}

namespace
{
    struct SavedField
    {
        const char* name;
        std::uint32_t* value;
    };

    std::vector<SavedField> SavedFields()
    {
        using namespace ArenaOffsets;
        return {
            {"GamePlayerOwner.MyPlayer", &GamePlayerOwner::MyPlayer},
            {"GameWorld.RegisteredPlayers", &ClientLocalGameWorld::RegisteredPlayers},
            {"GameWorld.MainPlayer", &ClientLocalGameWorld::MainPlayer},
            {"GameWorld.LocationId", &ClientLocalGameWorld::LocationId},
            {"ObservedPlayerView.Controller", &ObservedPlayerView::ObservedPlayerController},
            {"ObservedPlayerView.Side", &ObservedPlayerView::Side},
            {"ObservedPlayerView.IsAI", &ObservedPlayerView::IsAI},
            {"ObservedPlayerView.ProfileId", &ObservedPlayerView::ProfileId},
            {"ObservedPlayerView.NickName", &ObservedPlayerView::NickName},
            {"ObservedPlayerView.PlayerBody", &ObservedPlayerView::PlayerBody},
            {"ObservedPlayerView.LookTransform", &ObservedPlayerView::PlayerLookRaycastTransform},
            {"ObservedPlayerController.Movement", &ObservedPlayerController::MovementController},
            {"ObservedPlayerController.Inventory", &ObservedPlayerController::InventoryController},
            {"ObservedMovementController.StateContext", &ObservedMovementController::StateContext},
            {"ObservedPlayerStateContext.Rotation", &ObservedPlayerStateContext::Rotation},
            {"InventoryController.Inventory", &InventoryController::Inventory},
            {"Inventory.Equipment", &Inventory::Equipment},
            {"CompoundItem.Slots", &CompoundItem::Slots},
            {"Slot.ContainedItem", &Slot::ContainedItem},
            {"Slot.Id", &Slot::Id},
            {"LootItem.Template", &LootItem::Template},
            {"ItemTemplate.Id", &ItemTemplate::Id},
            {"Player.GameWorld", &Player::GameWorld},
            {"Player.MovementContext", &Player::MovementContext},
            {"Player.LookTransform", &Player::PlayerLookRaycastTransform},
            {"Player.InventoryController", &Player::InventoryController},
            {"Player.ProceduralWeaponAnimation", &Player::ProceduralWeaponAnimation},
            {"Player.HandsController", &Player::HandsController},
            {"Player.PlayerBones", &Player::PlayerBones},
            {"FirearmController.Firearms", &FirearmController::Firearms},
            {"FirearmController.GunBaseTransform", &FirearmController::GunBaseTransform},
            {"FirearmController.Fireport", &FirearmController::Fireport},
            {"Firearms.Fireport", &Firearms::Fireport},
            {"BifacialTransform.Original", &BifacialTransform::Original},
            {"PlayerBones.Fireport", &PlayerBones::Fireport},
            {"ProceduralWeaponAnimation.HandsContainer", &ProceduralWeaponAnimation::HandsContainer},
            {"ProceduralWeaponAnimation.IsAiming", &ProceduralWeaponAnimation::IsAiming},
            {"ProceduralWeaponAnimation.Optics", &ProceduralWeaponAnimation::Optics},
            {"SightNBone.Mod", &SightNBone::Mod},
            {"SightNBone.Bone", &SightNBone::Bone},
            {"SightComponent.Template", &SightComponent::Template},
            {"SightComponent.ScopeSelectedModes", &SightComponent::ScopeSelectedModes},
            {"SightComponent.SelectedScope", &SightComponent::SelectedScope},
            {"SightComponent.ScopeZoomValue", &SightComponent::ScopeZoomValue},
            {"SightInterface.Zooms", &SightInterface::Zooms},
            {"PlayerSpring.Fireport", &PlayerSpring::Fireport},
            {"MovementContext.Rotation", &MovementContext::Rotation},
            {"PlayerBody.SkeletonRootJoint", &PlayerBody::SkeletonRootJoint},
            {"DizSkinningSkeleton.Values", &DizSkinningSkeleton::Values},
            {"OpticCameraManager.Camera", &OpticCameraManager::Camera},
            {"OpticCameraManager.CurrentOpticSight", &OpticCameraManager::CurrentOpticSight},
            {"OpticSight.ScopeTransform", &OpticSight::ScopeTransform},
            {"CameraManager.OpticCameraManager", &CameraManager::OpticCameraManager},
            {"CameraManager.Camera", &CameraManager::Camera},
            {"Unity.AllCameras.Items", &UnityOffsets::AllCameras::Items},
            {"Unity.AllCameras.Count", &UnityOffsets::AllCameras::Count},
            {"Unity.AllCameras.Capacity", &UnityOffsets::AllCameras::Capacity},
            {"Unity.Camera.ViewMatrix", &UnityOffsets::Camera::ViewMatrix},
            {"Unity.Camera.Fov", &UnityOffsets::Camera::Fov},
            {"Unity.Camera.Aspect", &UnityOffsets::Camera::AspectRatio},
            {"Unity.GoObjectClass", &UnityOffsets::GoObjectClass},
            {"Unity.GoName", &UnityOffsets::GoName},
            {"Unity.GameObjectManager.LastActiveNode", &UnityOffsets::GameObjectManager::LastActiveNode},
            {"Unity.GameObjectManager.ActiveNodes", &UnityOffsets::GameObjectManager::ActiveNodes},
            {"Unity.LinkedListNode.Previous", &UnityOffsets::LinkedListNode::Previous},
            {"Unity.LinkedListNode.Next", &UnityOffsets::LinkedListNode::Next},
            {"Unity.LinkedListNode.ThisObject", &UnityOffsets::LinkedListNode::ThisObject},
            {"Unity.GameObject.ObjectClass", &UnityOffsets::GameObject::ObjectClass},
            {"Unity.GameObject.Components", &UnityOffsets::GameObject::Components},
            {"Unity.GameObject.Name", &UnityOffsets::GameObject::Name},
            {"Unity.Component.ObjectClass", &UnityOffsets::Component::ObjectClass},
            {"Unity.Component.GameObject", &UnityOffsets::Component::GameObject},
            {"Unity.ComponentArray.Size", &UnityOffsets::ComponentArray::Size},
            {"Unity.ComponentArray.Capacity", &UnityOffsets::ComponentArray::Capacity},
            {"Unity.ComponentArray.EntryComponent", &UnityOffsets::ComponentArray::EntryComponent},
            {"Unity.ComponentArray.EntryStride", &UnityOffsets::ComponentArray::EntryStride},
            {"Unity.Transform.ManagedNativePointer", &UnityOffsets::Transform::ManagedNativePointer},
            {"Unity.Transform.ObjectClassInternal", &UnityOffsets::Transform::ObjectClassInternal},
            {"Unity.TransformAccess.Hierarchy", &UnityOffsets::TransformAccess::Hierarchy},
            {"Unity.TransformAccess.Index", &UnityOffsets::TransformAccess::Index},
            {"Unity.TransformHierarchy.Vertices", &UnityOffsets::TransformHierarchy::Vertices},
            {"Unity.TransformHierarchy.Indices", &UnityOffsets::TransformHierarchy::Indices},
            {"Unity.TransformHierarchy.WorldPosition", &UnityOffsets::TransformHierarchy::WorldPosition},
            {"Unity.TransformHierarchy.WorldRotation", &UnityOffsets::TransformHierarchy::WorldRotation},
        };
    }

    std::filesystem::path SavedOffsetPath()
    {
        std::array<wchar_t, MAX_PATH> executable{};
        const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length == executable.size())
            return {};
        return std::filesystem::path(std::wstring(executable.data(), length)).parent_path() / "configs" / "arena-offsets.json";
    }

    bool ModuleStamp(const MemoryClient& memory, const char* module, nlohmann::json& stamp)
    {
        std::uint64_t base = 0, size = 0;
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 nt{};
        if (!memory.ModuleInfo(module, base, size) || !memory.TryRead(base, dos, true) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
            dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 || !memory.TryRead(base + static_cast<std::uint32_t>(dos.e_lfanew), nt, true) ||
            nt.Signature != IMAGE_NT_SIGNATURE)
            return false;
        stamp = {{"imageSize", size}, {"timestamp", nt.FileHeader.TimeDateStamp}};
        return true;
    }

    bool LoadCompiledFallback(const MemoryClient& memory, std::string& error)
    {
        nlohmann::json gameStamp, unityStamp;
        const nlohmann::json expectedGameStamp = {{"imageSize", 158810112ULL}, {"timestamp", 1793203954U}};
        const nlohmann::json expectedUnityStamp = {{"imageSize", 34328576ULL}, {"timestamp", 1792687880U}};
        if (!ModuleStamp(memory, TargetProfile::GameAssemblyModule, gameStamp) ||
            !ModuleStamp(memory, TargetProfile::UnityPlayerModule, unityStamp) ||
            gameStamp != expectedGameStamp || unityStamp != expectedUnityStamp)
        {
            error = "No saved offsets and the compiled fallback does not match this game build. Run Update Offsets.";
            return false;
        }

        std::uint64_t gameBase = 0, table = 0, owner = 0, nameAddress = 0;
        char name[64]{};
        if (!memory.ModuleBase(TargetProfile::GameAssemblyModule, gameBase) ||
            !Pointer(memory, gameBase + ArenaOffsets::Special::TypeInfoTableRva, table) ||
            !Pointer(memory, table + static_cast<std::uint64_t>(ArenaOffsets::Special::GamePlayerOwnerTypeIndex) * 8, owner) ||
            !Pointer(memory, owner + ArenaOffsets::Il2CppClass::Name, nameAddress) ||
            !memory.Read(nameAddress, name, sizeof(name), true) ||
            std::strncmp(name, "GamePlayerOwner", sizeof(name)) != 0)
        {
            error = "The compiled Arena fallback failed live TypeInfoTable validation. Run Update Offsets.";
            return false;
        }

        std::uint64_t unityBase = 0, gom = 0, activeNode = 0, firstObject = 0;
        if (!memory.ModuleBase(TargetProfile::UnityPlayerModule, unityBase) ||
            !Pointer(memory, unityBase + UnityOffsets::GameObjectManagerRva, gom) ||
            !Pointer(memory, gom + UnityOffsets::GameObjectManager::ActiveNodes, activeNode) ||
            !Pointer(memory, activeNode + UnityOffsets::LinkedListNode::ThisObject, firstObject))
        {
            error = "The compiled Unity fallback failed live GameObjectManager validation. Run Update Offsets.";
            return false;
        }

        UnityOffsets::RuntimeValidated = true;
        UnityOffsets::NativeLayoutValidated = true;
        ArenaOffsets::Special::OpticLayoutResolved = true;
        error.clear();
        Log::Write("Resolver: using the live-validated compiled Arena offset profile for this exact module build.");
        return true;
    }
}

std::string RuntimeResolver::OffsetFilePath()
{
    return SavedOffsetPath().string();
}

bool RuntimeResolver::DetectBuildIdentity(const MemoryClient& memory, BuildIdentity& identity)
{
    identity = {};
    nlohmann::json gameStamp, unityStamp;
    if (!ModuleStamp(memory, TargetProfile::GameAssemblyModule, gameStamp) || !ModuleStamp(memory, TargetProfile::UnityPlayerModule, unityStamp))
        return false;
    identity.gameAssemblyImageSize = gameStamp.at("imageSize").get<std::uint64_t>();
    identity.gameAssemblyTimestamp = gameStamp.at("timestamp").get<std::uint32_t>();
    identity.unityPlayerImageSize = unityStamp.at("imageSize").get<std::uint64_t>();
    identity.unityPlayerTimestamp = unityStamp.at("timestamp").get<std::uint32_t>();
    return identity.gameAssemblyImageSize != 0 && identity.gameAssemblyTimestamp != 0 && identity.unityPlayerImageSize != 0 && identity.unityPlayerTimestamp != 0;
}

bool RuntimeResolver::SaveOffsets(const MemoryClient& memory, std::string& error)
{
    try
    {
        nlohmann::json gameStamp, unityStamp;
        if (!ModuleStamp(memory, TargetProfile::GameAssemblyModule, gameStamp) || !ModuleStamp(memory, TargetProfile::UnityPlayerModule, unityStamp) ||
            !ArenaOffsets::Special::TypeInfoTableRva || !UnityOffsets::RuntimeValidated || !UnityOffsets::NativeLayoutValidated || UnityOffsets::Version.empty() ||
            !UnityOffsets::TransformHierarchy::WorldPosition || !ArenaOffsets::ProceduralWeaponAnimation::IsAiming ||
            !ArenaOffsets::ProceduralWeaponAnimation::Optics || !ArenaOffsets::SightNBone::Mod || !ArenaOffsets::SightNBone::Bone ||
            !ArenaOffsets::SightComponent::Template || !ArenaOffsets::SightComponent::ScopeSelectedModes || !ArenaOffsets::SightComponent::SelectedScope ||
            !ArenaOffsets::SightComponent::ScopeZoomValue || !ArenaOffsets::SightInterface::Zooms ||
            !ArenaOffsets::OpticCameraManager::CurrentOpticSight || !ArenaOffsets::OpticSight::ScopeTransform ||
            UnityOffsets::TransformAccess::Index != UnityOffsets::TransformAccess::Hierarchy + 8 ||
            UnityOffsets::TransformHierarchy::WorldRotation != UnityOffsets::TransformHierarchy::WorldPosition + 0x10)
        {
            error = "Target module identity or a required Arena offset group is unavailable.";
            return false;
        }
        nlohmann::json fields = nlohmann::json::object();
        for (const auto& field : SavedFields())
            fields[field.name] = HexOffset(*field.value);
        const nlohmann::json document = {
            {"version", 5}, {"gameAssembly", gameStamp}, {"unityPlayer", unityStamp},
            {"unityVersion", UnityOffsets::Version},
            {"opticLayoutResolved", ArenaOffsets::Special::OpticLayoutResolved},
            {"typeInfoTableRva", HexOffset(ArenaOffsets::Special::TypeInfoTableRva)},
            {"gamePlayerOwnerTypeIndex", HexOffset(ArenaOffsets::Special::GamePlayerOwnerTypeIndex)},
            {"cameraManagerGetInstanceRva", HexOffset(ArenaOffsets::CameraManager::GetInstanceRva)},
            {"allCamerasRva", HexOffset(UnityOffsets::AllCamerasRva)},
            {"gameObjectManagerRva", HexOffset(UnityOffsets::GameObjectManagerRva)},
            {"unityValidated", UnityOffsets::RuntimeValidated},
            {"nativeUnityValidated", UnityOffsets::NativeLayoutValidated},
            {"fields", std::move(fields)}
        };
        const auto path = SavedOffsetPath();
        if (path.empty())
        {
            error = "Application folder could not be determined.";
            return false;
        }
        std::filesystem::create_directories(path.parent_path());
        const auto temporary = std::filesystem::path(path.wstring() + L".tmp");
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file << document.dump(2) << '\n';
            file.flush();
            if (!file.good())
            {
                error = "Could not write temporary offset file.";
                return false;
            }
        }
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            error = "Could not replace arena-offsets.json.";
            return false;
        }
        error.clear();
        return true;
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
        return false;
    }
}

bool RuntimeResolver::LoadSavedOffsets(const MemoryClient& memory, std::string& error)
{
    try
    {
        const auto path = SavedOffsetPath();
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return LoadCompiledFallback(memory, error);
        const auto document = nlohmann::json::parse(file);
        const auto version = document.at("version").get<int>();
        if (version != 2 && version != 3 && version != 4 && version != 5)
        {
            error = "Saved offset format is unsupported. Run Update Offsets.";
            return false;
        }
        nlohmann::json gameStamp, unityStamp;
        if (!ModuleStamp(memory, TargetProfile::GameAssemblyModule, gameStamp) || !ModuleStamp(memory, TargetProfile::UnityPlayerModule, unityStamp) ||
            document.at("gameAssembly") != gameStamp || document.at("unityPlayer") != unityStamp)
        {
            error = "Saved offsets do not match the current game build. Run Update Offsets.";
            return false;
        }
        const auto typeRva = ReadUnsignedJson(document.at("typeInfoTableRva"));
        const auto ownerIndex = ReadUnsignedJson32(document.at("gamePlayerOwnerTypeIndex"));
        const auto unityVersion = document.at("unityVersion").get<std::string>();
        const auto gomRva = ReadUnsignedJson32(document.at("gameObjectManagerRva"));
        const auto unityValidated = document.at("unityValidated").get<bool>();
        const auto nativeUnityValidated = document.at("nativeUnityValidated").get<bool>();
        const bool opticLayoutResolved = version >= 5 && document.value("opticLayoutResolved", false);
        std::uint64_t base = 0, table = 0, owner = 0, nameAddress = 0;
        char name[64]{};
        if (!typeRva || !memory.ModuleBase(TargetProfile::GameAssemblyModule, base) || !Pointer(memory, base + typeRva, table) ||
            !Pointer(memory, table + static_cast<std::uint64_t>(ownerIndex) * 8, owner) ||
            !Pointer(memory, owner + ArenaOffsets::Il2CppClass::Name, nameAddress) ||
            !memory.Read(nameAddress, name, sizeof(name), true) || std::strncmp(name, "GamePlayerOwner", sizeof(name)) != 0)
        {
            error = "Saved TypeInfoTable did not validate against the live game. Run Update Offsets.";
            return false;
        }
        const auto& fields = document.at("fields");
        const auto bindings = SavedFields();
        std::vector<std::uint32_t> values;
        values.reserve(bindings.size());
        for (const auto& field : bindings)
        {
            const auto saved = fields.find(field.name);
            if (saved != fields.end())
                values.push_back(ReadUnsignedJson32(*saved));
            else if (version < 4)
                values.push_back(*field.value);
            else
                throw std::runtime_error(std::string("missing field ") + field.name);
        }

        std::uint64_t unityBase = 0, gom = 0, activeNode = 0, firstObject = 0;
        const auto savedField = [&](const char* name) { return ReadUnsignedJson32(fields.at(name)); };
        if (unityVersion.empty() || !unityValidated || !nativeUnityValidated || !gomRva ||
            !savedField("Unity.TransformAccess.Hierarchy") || !savedField("Unity.TransformAccess.Index") ||
            !savedField("Unity.TransformHierarchy.Vertices") || !savedField("Unity.TransformHierarchy.Indices") ||
            !savedField("Unity.TransformHierarchy.WorldPosition") ||
            savedField("Unity.TransformAccess.Index") != savedField("Unity.TransformAccess.Hierarchy") + 8 ||
            savedField("Unity.TransformHierarchy.WorldRotation") != savedField("Unity.TransformHierarchy.WorldPosition") + 0x10 ||
            !memory.ModuleBase(TargetProfile::UnityPlayerModule, unityBase) || !Pointer(memory, unityBase + gomRva, gom) ||
            !Pointer(memory, gom + savedField("Unity.GameObjectManager.ActiveNodes"), activeNode) ||
            !Pointer(memory, activeNode + savedField("Unity.LinkedListNode.ThisObject"), firstObject))
        {
            error = "Saved Arena native Unity layout did not validate against the live process. Run Update Offsets.";
            return false;
        }
        for (std::size_t index = 0; index < bindings.size(); ++index)
            *bindings[index].value = values[index];
        ArenaOffsets::Special::TypeInfoTableRva = typeRva;
        ArenaOffsets::Special::GamePlayerOwnerTypeIndex = ownerIndex;
        ArenaOffsets::Special::OpticLayoutResolved = opticLayoutResolved;
        ArenaOffsets::CameraManager::GetInstanceRva = ReadUnsignedJson32(document.at("cameraManagerGetInstanceRva"));
        ArenaOffsets::CameraManager::ClassAddress = 0; 
        UnityOffsets::AllCamerasRva = ReadUnsignedJson32(document.at("allCamerasRva"));
        UnityOffsets::GameObjectManagerRva = gomRva;
        UnityOffsets::Version = unityVersion;
        UnityOffsets::RuntimeValidated = unityValidated;
        UnityOffsets::NativeLayoutValidated = nativeUnityValidated;
        error.clear();
        return true;
    }
    catch (const std::exception& exception)
    {
        error = std::string("Saved offsets are incomplete or invalid: ") + exception.what();
        return false;
    }
}
