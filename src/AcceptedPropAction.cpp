#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/ZAction.h>
#include <Glacier/ZActor.h>
#include <Glacier/ZObject.h>
#include <Glacier/ZSpatialEntity.h>

#include "AcceptedPropAction.h"
#include "VacuumInteraction.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam).
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uint32_t SubactionPin = 0x214D6085;
constexpr uint32_t LegacyActionPin = 0xB2FD713E;
constexpr uintptr_t LegacyActionPinSlot = 0x3A5705C;
constexpr uintptr_t ActionInfoType = 0x462AB68;
constexpr uintptr_t SubactionVtable = 0x1D6EBC8;
constexpr uintptr_t LegacyActionVtable = 0x1D70828;
constexpr uintptr_t ManagerSlot = 0x30CCB98;
constexpr uintptr_t ManagerVtable = 0x1DDD1E0;
constexpr uintptr_t ManagerInterfaceVtable = 0x1DDD1D0;

struct ActionInfo {
    EActionType type;
    ZEntityRef actor;
    uintptr_t actorInterface;
    ZEntityRef target;
};

struct NativeArray {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct NativeString {
    uint32_t length;
    uintptr_t chars;
};

struct PromptEntry {
    std::byte beforeInput[0x28];
    EHM5GameInputFlag input;
    EActionType type;
    std::byte beforeHidden[0x79];
    uint8_t hidden;
    std::byte beforeAction[0x86];
    uintptr_t legacyAction;
    uintptr_t subactionEntity;
    uintptr_t subaction;
    std::byte beforeSelection[4];
    uint32_t selection;
};

static_assert(sizeof(ActionInfo) == 0x20 && offsetof(ActionInfo, actor) == 8 && offsetof(ActionInfo, target) == 0x18);
static_assert(sizeof(NativeString) == sizeof(ZString) && offsetof(NativeString, chars) == 8);
static_assert(offsetof(PromptEntry, hidden) == 0xA9 && offsetof(PromptEntry, legacyAction) == 0x130 &&
    offsetof(PromptEntry, subaction) == 0x140 && offsetof(PromptEntry, selection) == 0x14C && sizeof(PromptEntry) == 0x150);
static_assert(offsetof(ZSubaction, m_Object) == 0x30 && offsetof(ZSubaction, m_rContextObjectSpatial) == 0xC8 &&
    offsetof(ZSubaction, m_rKeywords) == 0x140 && offsetof(ZSubaction, m_eActionType) == 0x184 &&
    offsetof(ZSubaction, m_sPromptText) == 0x190 && offsetof(ZHM5Action, m_sActionName) == 0x78 &&
    offsetof(ZHM5Action, m_eActionType) == 0x148);

std::atomic<uintptr_t> gameBase = 0;
std::atomic<bool> promptLayoutVerified = false;
std::atomic<bool> contextLayoutVerified = false;

template<class T>
bool ReadMemory(uintptr_t address, uintptr_t offset, T& result) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (address < 0x10000 || address > std::numeric_limits<uintptr_t>::max() - offset - sizeof(T) ||
        (address + offset) % alignof(T) != 0) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address + offset),
        &result, sizeof(T), &bytesRead) && bytesRead == sizeof(T);
}

template<size_t Size>
bool MatchesBytes(uintptr_t base, uintptr_t rva, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(base, rva, actual) && actual == expected;
}

bool MatchesVtable(uintptr_t object, uintptr_t expected) {
    uintptr_t vtable = 0;
    return ReadMemory(object, 0, vtable) && vtable == expected;
}

template<class T>
T* QueryLiveInterface(const ZEntityRef& reference) {
    const auto* entity = reference.GetEntity();
    const auto* type = entity ? entity->GetType() : nullptr;
    return type && type->m_pInterfaceData && Globals::TypeRegistry ? reference.QueryInterface<T>() : nullptr;
}

bool IsInstantPropType(EActionType type) {
    return type == EActionType::AT_GENERIC || type == EActionType::AT_USE_NORMAL ||
        type == EActionType::AT_USE_DOWN || type == EActionType::AT_USE_QUICK;
}

bool IsVrActive(uintptr_t base) {
    int32_t mode = 0;
    uint8_t enabled = 0;
    uint8_t inactive = 0;
    if (!ReadMemory(base, 0x318B308, mode) || !ReadMemory(base, 0x318B30C, enabled) || enabled != 1 ||
        !ReadMemory(base, 0x30CE63F, inactive) || inactive != 0) {
        return false;
    }
    if (mode == 1) {
        return true;
    }
    int32_t current = 0;
    uint8_t live = 0;
    return mode == 2 && ReadMemory(base, 0x318B314, current) && current == 2 &&
        ReadMemory(base, 0x318B30F, live) && live == 1;
}

std::optional<EHeroHand> ReadPromptHand(uintptr_t base, uintptr_t action, const ZEntityRef& emitter,
    EActionType type, bool legacy) {
    uintptr_t managerInterface = 0;
    if (!promptLayoutVerified.load(std::memory_order_acquire) || !IsVrActive(base) ||
        !ReadMemory(base, ManagerSlot, managerInterface) ||
        !MatchesVtable(managerInterface, base + ManagerInterfaceVtable)) {
        return {};
    }
    const auto manager = managerInterface - sizeof(uintptr_t);
    NativeArray prompts{};
    if (!MatchesVtable(manager, base + ManagerVtable) || !ReadMemory(manager, 0x38, prompts) ||
        (prompts.flags & (1ull << 62)) != 0 || prompts.end < prompts.begin ||
        (prompts.end - prompts.begin) % sizeof(PromptEntry) != 0) {
        return {};
    }
    const auto count = (prompts.end - prompts.begin) / sizeof(PromptEntry);
    if (count > 128) {
        return {};
    }
    std::optional<EHeroHand> result;
    for (size_t i = 0; i < count; ++i) {
        PromptEntry prompt{};
        if (!ReadMemory(prompts.begin, i * sizeof(prompt), prompt)) {
            return {};
        }
        const bool sameAction = legacy ? prompt.legacyAction == action && !prompt.subaction :
            prompt.subaction == action && prompt.subactionEntity == reinterpret_cast<uintptr_t>(emitter.m_pObj);
        if (!sameAction || prompt.type != type || prompt.selection != 1 || prompt.hidden != 0) {
            continue;
        }
        if (result || (prompt.input != EHM5GameInputFlag::eGameInputActionPerform &&
            prompt.input != EHM5GameInputFlag::eGameInputActionPerformLeft)) {
            return {};
        }
        result = prompt.input == EHM5GameInputFlag::eGameInputActionPerformLeft ? EHeroHand::Left : EHeroHand::Right;
    }
    return result;
}

std::string ReadLabel(uintptr_t action, uintptr_t offset) {
    NativeString text{};
    if (!ReadMemory(action, offset, text)) {
        return {};
    }
    const auto length = text.length & 0x3FFFFFFF;
    if (!length || length > 160 || text.chars < 0x10000) {
        return {};
    }
    std::string label(length, '\0');
    SIZE_T bytesRead = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(text.chars), label.data(),
        label.size(), &bytesRead) || bytesRead != label.size()) {
        return {};
    }
    for (auto& character : label) {
        if (static_cast<unsigned char>(character) < 32) {
            character = ' ';
        }
    }
    return label;
}

} // namespace

bool InitializeAcceptedPropAction() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadMemory(base, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 0x1000 ||
        !ReadMemory(base, dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.TimeDateStamp != GameTimestamp ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage != GameImageSize ||
        nt.OptionalHeader.CheckSum != GameChecksum) {
        return false;
    }

    constexpr auto subactionInfo = std::to_array<uint8_t>({
        0x8B, 0x81, 0x84, 0x01, 0x00, 0x00, 0x41, 0x8B, 0xF8, 0x89, 0x44, 0x24, 0x30,
        0x48, 0x8B, 0xD9, 0x48, 0x8B, 0x02, 0x48, 0x89, 0x44, 0x24, 0x38, 0x48, 0x8B, 0x42, 0x08,
        0x48, 0x89, 0x44, 0x24, 0x40, 0x48, 0x8B, 0x41, 0x30, 0x48, 0x85, 0xC0, 0x75, 0x10,
        0x48, 0x8B, 0x81, 0xE0, 0x02, 0x00, 0x00,
    });
    constexpr auto subactionType = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0xA8, 0x51, 0x46, 0x04});
    constexpr auto subactionPin = std::to_array<uint8_t>({
        0x8B, 0x15, 0x48, 0xBE, 0xB7, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0xEE, 0x90, 0xD7, 0x00,
    });
    constexpr auto legacyInfo = std::to_array<uint8_t>({
        0x8B, 0x83, 0x48, 0x01, 0x00, 0x00, 0x89, 0x45, 0xA7, 0x49, 0x8B, 0x07, 0x48, 0x89, 0x45, 0xAF,
        0x49, 0x8B, 0x47, 0x08, 0x48, 0x89, 0x45, 0xB7, 0x48, 0x8B, 0x43, 0x30, 0x48, 0x89, 0x45, 0xBF,
        0x48, 0x8D, 0x05, 0x61, 0xAD, 0x47, 0x04,
    });
    constexpr auto legacyPin = std::to_array<uint8_t>({
        0x8B, 0x15, 0x20, 0x72, 0x8A, 0x03, 0x4C, 0x8D, 0x45, 0xC7, 0xE8, 0xAB, 0xEC, 0xD8, 0x00,
    });
    constexpr auto legacyInit = std::to_array<uint8_t>({0x89, 0x15, 0xD7, 0x08, 0xA5, 0x03, 0xC3});
    if (!MatchesBytes(base, 0x1C597A, subactionInfo) || !MatchesBytes(base, 0x1C59B9, subactionType) ||
        !MatchesBytes(base, 0x1C59F2, subactionPin) || !MatchesBytes(base, 0x1AFDE0, legacyInfo) ||
        !MatchesBytes(base, 0x1AFE36, legacyPin) || !MatchesBytes(base, 0x677F, legacyInit)) {
        return false;
    }

    constexpr auto contextRefs = std::to_array<uint8_t>({
        0x4C, 0x89, 0x81, 0xC8, 0x00, 0x00, 0x00, 0x4C, 0x89, 0x81, 0xD0, 0x00, 0x00, 0x00,
    });
    constexpr auto contextPropertyOffset = std::to_array<uint8_t>({0xC8, 0x00, 0x00, 0x00});
    contextLayoutVerified.store(MatchesBytes(base, 0x1C26B1, contextRefs) &&
        MatchesBytes(base, 0x1D95358, contextPropertyOffset), std::memory_order_release);

    constexpr auto managerSlot = std::to_array<uint8_t>({0x4C, 0x89, 0x35, 0x1E, 0x2E, 0xD7, 0x02});
    constexpr auto managerPrompts = std::to_array<uint8_t>({0x4D, 0x8D, 0x57, 0x38});
    constexpr auto promptAction = std::to_array<uint8_t>({
        0x4C, 0x89, 0x87, 0x30, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x02, 0x48, 0x89, 0x87, 0x38, 0x01, 0x00, 0x00,
        0x48, 0x8B, 0x42, 0x08, 0x48, 0x89, 0x87, 0x40, 0x01, 0x00, 0x00,
    });
    constexpr auto vrState = std::to_array<uint8_t>({
        0x40, 0x38, 0x35, 0x39, 0xF1, 0xE2, 0x02, 0x48, 0x89, 0x45, 0xD7, 0x74, 0x44,
        0x40, 0x38, 0x35, 0x5F, 0x24, 0xD7, 0x02, 0x75, 0x3B,
    });
    promptLayoutVerified.store(MatchesBytes(base, 0x359D73, managerSlot) && MatchesBytes(base, 0x35C23D, managerPrompts) &&
        MatchesBytes(base, 0x34CFCF, promptAction) && MatchesBytes(base, 0x35C1CC, vrState), std::memory_order_release);
    gameBase.store(base, std::memory_order_release);
    return true;
}

bool IsAcceptedPropActionPin(uint32_t pin) {
    return (pin == SubactionPin || pin == LegacyActionPin) && gameBase.load(std::memory_order_acquire) != 0;
}

std::optional<AcceptedPropAction> ReadAcceptedPropAction(
    const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data, const ZEntityRef& localPlayer) {
    const auto base = gameBase.load(std::memory_order_acquire);
    if (!base || (pin != SubactionPin && pin != LegacyActionPin) || !emitter || !localPlayer ||
        reinterpret_cast<uintptr_t>(data.GetTypeID()) != base + ActionInfoType) {
        return {};
    }
    const bool legacy = pin == LegacyActionPin;
    uint32_t runtimePin = 0;
    if (legacy && (!ReadMemory(base, LegacyActionPinSlot, runtimePin) || runtimePin != LegacyActionPin)) {
        return {};
    }

    ActionInfo info{};
    if (!ReadMemory(reinterpret_cast<uintptr_t>(data.GetData()), 0, info) || info.actor != localPlayer ||
        !info.actorInterface) {
        return {};
    }
    const auto expectedVtable = base + (legacy ? LegacyActionVtable : SubactionVtable);
    auto object = reinterpret_cast<uintptr_t>(emitter.GetEntity());
    if (!MatchesVtable(object, expectedVtable)) {
        object = legacy ? reinterpret_cast<uintptr_t>(QueryLiveInterface<ZHM5Action>(emitter)) :
            reinterpret_cast<uintptr_t>(QueryLiveInterface<ZSubaction>(emitter));
        if (!MatchesVtable(object, expectedVtable)) {
            return {};
        }
    }

    ZEntityRef target;
    EActionType actionType = EActionType::AT_INVALID;
    if (!ReadMemory(object, 0x30, target) || !ReadMemory(object, legacy ? 0x148 : 0x184, actionType) ||
        actionType != info.type) {
        return {};
    }
    if (!legacy && !target) {
        uintptr_t parent = 0;
        if (!ReadMemory(object, 0x2E0, parent) || (parent &&
            (!MatchesVtable(parent, base + LegacyActionVtable) || !ReadMemory(parent, 0x30, target)))) {
            return {};
        }
    }
    if (target != info.target || target == localPlayer) {
        return {};
    }

    const auto authored = FindAuthoredPropActionTarget(emitter, target);
    const auto kind = authored ? authored->kind : PropActionKind::Generic;
    if (!authored) {
        if (!IsInstantPropType(info.type)) {
            return {};
        }
        if (!legacy) {
            uintptr_t keywords = 0;
            uintptr_t requiredItem = 0;
            uintptr_t motion = 0;
            uint8_t interruptible = 0;
            if (!ReadMemory(object, 0x140, keywords) || keywords || !ReadMemory(object, 0x150, requiredItem) || requiredItem ||
                !ReadMemory(object, 0x2A0, motion) || motion || !ReadMemory(object, 0x178, interruptible) || interruptible) {
                return {};
            }
        }
    }
    if (authored) {
        target = authored->target;
    } else if (!target) {
        TEntityRef<ZSpatialEntity> context{};
        if (legacy || !contextLayoutVerified.load(std::memory_order_acquire) || !ReadMemory(object, 0xC8, context) ||
            !context || context.m_entityRef == localPlayer ||
            QueryLiveInterface<ZSpatialEntity>(context.m_entityRef) != context.m_pInterfaceRef) {
            return {};
        }
        target = context.m_entityRef;
    }
    if (!authored && (QueryLiveInterface<IItem>(target) || QueryLiveInterface<ZActor>(target))) {
        return {};
    }
    return AcceptedPropAction{info.type, target, ReadPromptHand(base, object, emitter, info.type, legacy),
        ReadLabel(object, legacy ? 0x78 : 0x190), kind};
}
