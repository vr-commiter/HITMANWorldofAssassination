#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/Enums.h>
#include <Glacier/ZRepository.h>

#include "InteractionHold.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam). The HUD's singleton stores its secondary interface.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uintptr_t ManagerInterfaceSlot = 0x30CCB98;
constexpr uintptr_t ManagerVtable = 0x1DDD1E0;
constexpr uintptr_t ManagerInterfaceVtable = 0x1DDD1D0;
constexpr uintptr_t ControllerArray = 0x315E7B0;
constexpr uintptr_t SubactionVtable = 0x1D6EBC8;
constexpr uintptr_t RepositoryKeyVtable = 0x1EEF2E0;
constexpr uintptr_t MotionWiggleFloatVtable = 0x1DDD5C0;
constexpr uintptr_t MotionSpeedFloatVtable = 0x1DDD6A0;
constexpr uint64_t InlineArray = 1ull << 62;
constexpr float VrMotionPromptDuration = 0.35f;

struct NativeArray {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct NativeActionRef {
    uintptr_t entity;
    uintptr_t action;
};

struct NativeActionList {
    uintptr_t begin;
    size_t count;
};

struct NativeMotionProvider {
    uintptr_t action;
    uintptr_t object;
};

struct WiggleHand {
    uint32_t side;
    uint8_t active;
};

struct InteractionEntry {
    std::byte unused0;
    uint8_t inputHeld;
    std::byte beforeHidden[0xA7];
    uint8_t hidden;
    std::byte beforeMotionBlocked[6];
    uint8_t motionBlocked;
    std::byte beforeElapsed[0x17];
    float elapsed;
    float target;
    std::byte beforeAccepted[8];
    uint8_t accepted;
    std::byte beforeUnadjustedTarget[2];
    uint8_t unadjustedTarget;
    std::byte beforeActionEntity[0x5C];
    uintptr_t actionEntity;
    uintptr_t action;
    std::byte beforeSelection[4];
    uint32_t selection;
};

static_assert(sizeof(NativeArray) == 0x18);
static_assert(sizeof(NativeActionRef) == 0x10);
static_assert(offsetof(WiggleHand, active) == 4);
static_assert(static_cast<uint32_t>(EHeroHand::Left) == 0 && static_cast<uint32_t>(EHeroHand::Right) == 1);
static_assert(offsetof(InteractionEntry, hidden) == 0xA9 && offsetof(InteractionEntry, motionBlocked) == 0xB0 &&
    offsetof(InteractionEntry, elapsed) == 0xC8 && offsetof(InteractionEntry, actionEntity) == 0x138 &&
    offsetof(InteractionEntry, accepted) == 0xD8 && offsetof(InteractionEntry, unadjustedTarget) == 0xDB &&
    offsetof(InteractionEntry, action) == 0x140 && offsetof(InteractionEntry, selection) == 0x14C &&
    sizeof(InteractionEntry) == 0x150);
static_assert(offsetof(ZItemRepositoryKeyEntity, m_RepositoryId) == 0x18);

std::atomic<uintptr_t> gameBase = 0;
std::atomic<bool> vrMotionLayoutVerified = false;
std::atomic<bool> wiggleKeywordLayoutVerified = false;
std::atomic<bool> speedKeywordLayoutVerified = false;
std::atomic<bool> wiggleHandLayoutVerified = false;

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
    std::array<uint8_t, Size> bytes{};
    return ReadMemory(base, rva, bytes) && bytes == expected;
}

bool MatchesVtable(uintptr_t address, uintptr_t expected) {
    uintptr_t actual = 0;
    return ReadMemory(address, 0, actual) && actual == expected;
}

std::optional<NativeActionList> ReadActionList(uintptr_t owner, uintptr_t offset, size_t limit) {
    NativeArray actions{};
    if (!ReadMemory(owner, offset, actions)) {
        return {};
    }
    if ((actions.flags & InlineArray) != 0) {
        const auto count = actions.flags & 0xFF;
        if (count > 1 || count > limit) {
            return {};
        }
        return NativeActionList{owner + offset, count};
    }
    if (actions.end < actions.begin || (actions.end - actions.begin) % sizeof(NativeActionRef) != 0) {
        return {};
    }
    const auto count = (actions.end - actions.begin) / sizeof(NativeActionRef);
    if (count > limit) {
        return {};
    }
    return NativeActionList{actions.begin, count};
}

bool HasVrMotionSource(uintptr_t manager, const InteractionEntry& prompt) {
    if (!prompt.actionEntity || prompt.motionBlocked != 0 || prompt.unadjustedTarget != 1 ||
        prompt.target != VrMotionPromptDuration) {
        return false;
    }
    // This list is built from the active VR prompt records in the same HUD update.
    const auto actions = ReadActionList(manager, 0x68, 128);
    if (!actions) {
        return false;
    }
    for (size_t i = 0; i < actions->count; ++i) {
        NativeActionRef action{};
        if (!ReadMemory(actions->begin, i * sizeof(action), action)) {
            return false;
        }
        if (action.entity == prompt.actionEntity && action.action == prompt.action) {
            return true;
        }
    }
    return false;
}

bool MatchesControllerOwner(uintptr_t base, uintptr_t playerEntity) {
    NativeArray controllers{};
    if (!ReadMemory(base, ControllerArray, controllers)) {
        return false;
    }
    // A single controller makes the native HUD owner's selection unambiguous.
    const bool inlined = (controllers.flags & InlineArray) != 0;
    const bool oneController = inlined ? (controllers.flags & 0xFF) == 1 :
        controllers.end >= controllers.begin && controllers.end - controllers.begin == sizeof(uintptr_t);
    uintptr_t controller = 0;
    uintptr_t owner = 0;
    const auto entries = inlined ? base + ControllerArray : controllers.begin;
    return oneController && ReadMemory(entries, 0, controller) && ReadMemory(controller, 0xA8, owner) &&
        owner == playerEntity;
}

std::optional<ZRepositoryID> ReadRequiredItem(uintptr_t base, uintptr_t action) {
    TEntityRef<ZItemRepositoryKeyEntity> required;
    std::array<uint64_t, 2> id{};
    if (!ReadMemory(action, 0x148, required) || !required.m_entityRef ||
        !MatchesVtable(reinterpret_cast<uintptr_t>(required.m_pInterfaceRef), base + RepositoryKeyVtable) ||
        !ReadMemory(reinterpret_cast<uintptr_t>(required.m_pInterfaceRef),
            offsetof(ZItemRepositoryKeyEntity, m_RepositoryId), id) || (id[0] == 0 && id[1] == 0)) {
        return {};
    }
    std::optional<ZRepositoryID> result(std::in_place);
    result->m_nHigh = id[0];
    result->m_nLow = id[1];
    return result;
}

bool HasKeywordRef(uintptr_t owner, uintptr_t offset) {
    ZEntityRef keywords;
    uintptr_t entityType = 0;
    return ReadMemory(owner, offset, keywords) &&
        ReadMemory(reinterpret_cast<uintptr_t>(keywords.m_pObj), 0, entityType) && entityType != 0;
}

bool HasProviderItemKeywords(uintptr_t base, uintptr_t provider) {
    uintptr_t vtable = 0;
    if (!ReadMemory(provider, 0, vtable)) {
        return false;
    }
    if (vtable == base + MotionWiggleFloatVtable && wiggleKeywordLayoutVerified.load(std::memory_order_acquire)) {
        return HasKeywordRef(provider, 0x48);
    }
    if (vtable == base + MotionSpeedFloatVtable && speedKeywordLayoutVerified.load(std::memory_order_acquire)) {
        return HasKeywordRef(provider, 0x30);
    }
    return false;
}

std::optional<EHeroHand> ReadWiggleHand(uintptr_t base, uintptr_t provider) {
    WiggleHand hand{};
    if (!wiggleHandLayoutVerified.load(std::memory_order_acquire) ||
        !MatchesVtable(provider, base + MotionWiggleFloatVtable) || !ReadMemory(provider, 0x60, hand) ||
        hand.active != 1 || hand.side > 1) {
        return {};
    }
    return static_cast<EHeroHand>(hand.side);
}

bool FindUniqueMotionProvider(uintptr_t base, uintptr_t action, size_t depth, size_t& remaining, NativeMotionProvider& match) {
    uintptr_t provider = 0;
    if (depth == 0 || remaining == 0 || !MatchesVtable(action, base + SubactionVtable) ||
        !ReadMemory(action, 0x2A0, provider)) {
        return false;
    }
    --remaining;
    if (provider) {
        uintptr_t vtable = 0;
        if (match.object || !ReadMemory(provider, 0, vtable) || vtable < base || vtable >= base + GameImageSize) {
            return false;
        }
        match = { action, provider };
    }

    const auto children = ReadActionList(action, 0x280, remaining);
    if (!children) {
        return false;
    }
    for (size_t i = 0; i < children->count; ++i) {
        NativeActionRef child{};
        if (!ReadMemory(children->begin, i * sizeof(child), child) || !child.entity ||
            !FindUniqueMotionProvider(base, child.action, depth - 1, remaining, match)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool InitializeInteractionHold() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadMemory(base, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 0x1000 ||
        !ReadMemory(base, dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.TimeDateStamp != GameTimestamp ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != GameImageSize || nt.OptionalHeader.CheckSum != GameChecksum) {
        return false;
    }

    constexpr auto managerSlot = std::to_array<uint8_t>({0x4C, 0x89, 0x35, 0x1E, 0x2E, 0xD7, 0x02});
    constexpr auto controllerList = std::to_array<uint8_t>({0x48, 0x8D, 0x15, 0xA2, 0x31, 0xE0, 0x02});
    constexpr auto controllerOwner = std::to_array<uint8_t>({0x48, 0x8B, 0x9E, 0xA8, 0x00, 0x00, 0x00});
    constexpr auto promptArray = std::to_array<uint8_t>({0x48, 0x8B, 0x51, 0x48, 0x4C, 0x8B, 0xC1});
    constexpr auto selected = std::to_array<uint8_t>({0x83, 0xF8, 0x01, 0x0F, 0x85, 0x74, 0x01, 0x00, 0x00});
    constexpr auto accepted = std::to_array<uint8_t>({
        0xC6, 0x44, 0x1F, 0x01, 0x01, 0xC6, 0x40, 0x38, 0x01, 0xC6, 0x84, 0x1F, 0xD8, 0x00, 0x00, 0x00, 0x01,
    });
    constexpr auto readAction = std::to_array<uint8_t>({
        0x4C, 0x69, 0xE1, 0x50, 0x01, 0x00, 0x00, 0x4F, 0x8B, 0x94, 0x34, 0x40, 0x01, 0x00, 0x00,
    });
    constexpr auto readTiming = std::to_array<uint8_t>({
        0x80, 0xBA, 0xDB, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x8A, 0xCC, 0x00, 0x00, 0x00,
        0x75, 0x08, 0xF3, 0x0F, 0x58, 0x0D, 0x09, 0xB5, 0xC6, 0x01, 0x0F, 0x57, 0xC0, 0x0F, 0x2F, 0xC8,
        0x76, 0x10, 0xF3, 0x0F, 0x10, 0x82, 0xC8, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x5D, 0xC1, 0xF3, 0x0F, 0x5E, 0xC1,
    });
    if (!MatchesBytes(base, 0x359D73, managerSlot) || !MatchesBytes(base, 0x35B607, controllerList) ||
        !MatchesBytes(base, 0x3566A5, controllerOwner) || !MatchesBytes(base, 0x35D5D0, promptArray) ||
        !MatchesBytes(base, 0x357D4E, selected) || !MatchesBytes(base, 0x357D91, accepted) ||
        !MatchesBytes(base, 0x35C2C3, readAction) || !MatchesBytes(base, 0x34E5AE, readTiming)) {
        return false;
    }

    constexpr auto selectVrMotionArray = std::to_array<uint8_t>({0x4D, 0x8D, 0x75, 0x68, 0x49, 0x8B, 0xD4, 0x49, 0x8B, 0xCE});
    constexpr auto storeVrMotionSource = std::to_array<uint8_t>({
        0x48, 0x8D, 0x57, 0xF8, 0x49, 0x8B, 0xCE, 0xE8, 0x9B, 0xE8, 0xD4, 0xFF,
    });
    constexpr auto publishVrMotion = std::to_array<uint8_t>({
        0x48, 0x8B, 0x0B, 0xE8, 0x7E, 0x9E, 0xE6, 0xFF, 0x0F, 0x2F, 0xC7, 0x76, 0x11, 0xF3, 0x0F, 0x59,
        0xC6, 0xC6, 0x43, 0x98, 0x01, 0xC6, 0x43, 0x9B, 0x01, 0xF3, 0x0F, 0x11, 0x43, 0x88,
    });
    constexpr auto setVrMotionDuration = std::to_array<uint8_t>({
        0xC7, 0x84, 0x1F, 0xCC, 0x00, 0x00, 0x00, 0x33, 0x33, 0xB3, 0x3E,
    });
    constexpr auto vrMotionScale = std::to_array<uint8_t>({0x33, 0x33, 0xB3, 0x3E});
    constexpr auto checkItemRequirement = std::to_array<uint8_t>({
        0x48, 0x83, 0xB9, 0x50, 0x01, 0x00, 0x00, 0x00, 0x75, 0x0D,
        0x48, 0x83, 0xB9, 0x40, 0x01, 0x00, 0x00, 0x00,
    });
    constexpr auto readMotionProvider = std::to_array<uint8_t>({
        0x48, 0x8B, 0x89, 0xA0, 0x02, 0x00, 0x00, 0x48, 0x85, 0xC9, 0x74, 0x0B, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x20,
    });
    constexpr auto readMotionChildren = std::to_array<uint8_t>({
        0x48, 0x8D, 0x8B, 0x80, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x51, 0x10, 0x48, 0x8B, 0xC2,
    });
    constexpr auto maxChildProgress = std::to_array<uint8_t>({
        0x48, 0x8B, 0x4B, 0x08, 0xE8, 0x97, 0xFF, 0xFF, 0xFF, 0x0F, 0x2F, 0xF0, 0x77, 0x03, 0x0F, 0x28, 0xF0,
    });
    vrMotionLayoutVerified.store(MatchesBytes(base, 0x35B7BC, selectVrMotionArray) &&
        MatchesBytes(base, 0x35BA79, storeVrMotionSource) && MatchesBytes(base, 0x35BE8A, publishVrMotion) &&
        MatchesBytes(base, 0x357EC0, setVrMotionDuration) && MatchesBytes(base, 0x1FB9188, vrMotionScale) &&
        MatchesBytes(base, 0x1C745C, checkItemRequirement) && MatchesBytes(base, 0x1C5D22, readMotionProvider) &&
        MatchesBytes(base, 0x1C5D3C, readMotionChildren) && MatchesBytes(base, 0x1C5D70, maxChildProgress),
        std::memory_order_release);

    constexpr auto wiggleKeywordFilter = std::to_array<uint8_t>({
        0x41, 0xB9, 0x02, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x53, 0x48, 0x4C, 0x8B, 0xC0, 0x48, 0x8D, 0x0D,
        0x91, 0x4E, 0xE1, 0x02, 0xE8, 0x4C, 0x54, 0x91, 0x00, 0x84, 0xC0, 0x74, 0x04,
    });
    constexpr auto speedKeywordFilter = std::to_array<uint8_t>({
        0x41, 0xB9, 0x02, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x55, 0x30, 0x4C, 0x8B, 0xC0, 0x48, 0x8D, 0x0D,
        0xC2, 0x51, 0xE1, 0x02, 0xE8, 0x7D, 0x57, 0x91, 0x00, 0x84, 0xC0, 0x74, 0x04,
    });
    constexpr auto skipWiggle = std::to_array<uint8_t>({0x84, 0xC0, 0x0F, 0x85, 0x2F, 0x03, 0x00, 0x00});
    constexpr auto skipSpeed = std::to_array<uint8_t>({0x84, 0xC0, 0x0F, 0x85, 0xFB, 0x00, 0x00, 0x00});
    wiggleKeywordLayoutVerified.store(MatchesBytes(base, 0x3465DB, wiggleKeywordFilter) &&
        MatchesBytes(base, 0x346613, skipWiggle), std::memory_order_release);
    speedKeywordLayoutVerified.store(MatchesBytes(base, 0x3462AA, speedKeywordFilter) &&
        MatchesBytes(base, 0x3462DE, skipSpeed), std::memory_order_release);

    constexpr auto latchWiggleHand = std::to_array<uint8_t>({0xC6, 0x43, 0x64, 0x01, 0x89, 0x73, 0x60});
    constexpr auto clearWiggleHand = std::to_array<uint8_t>({0xC6, 0x43, 0x64, 0x00});
    constexpr auto getWiggleTrackingId = std::to_array<uint8_t>({
        0x85, 0xF6, 0x40, 0x0F, 0x95, 0xC7, 0x48, 0xC1, 0xE8, 0x3E, 0xFF, 0xC7,
    });
    constexpr auto selectWiggleTrack = std::to_array<uint8_t>({
        0x85, 0xFF, 0x74, 0x2A, 0x83, 0xEF, 0x01, 0x74, 0x15, 0x83, 0xFF, 0x01, 0x75, 0x20,
        0x0F, 0x28, 0x15, 0x4A, 0x98, 0xE1, 0x02, 0x0F, 0x28, 0x05, 0x53, 0x98, 0xE1, 0x02, 0xEB, 0x18,
        0x0F, 0x28, 0x15, 0xBA, 0x97, 0xE1, 0x02, 0x0F, 0x28, 0x05, 0xC3, 0x97, 0xE1, 0x02, 0xEB, 0x08,
    });
    wiggleHandLayoutVerified.store(MatchesBytes(base, 0x346699, latchWiggleHand) &&
        MatchesBytes(base, 0x346688, clearWiggleHand) && MatchesBytes(base, 0x346628, getWiggleTrackingId) &&
        MatchesBytes(base, 0x346841, selectWiggleTrack), std::memory_order_release);
    gameBase.store(base, std::memory_order_release);
    return true;
}

PlayerItemUseState ReadInteractionHold(const ZEntityRef& player, bool vrMotionOnly) {
    const auto base = gameBase.load(std::memory_order_acquire);
    uintptr_t managerInterface = 0;
    if (!base || !player || !MatchesControllerOwner(base, reinterpret_cast<uintptr_t>(player.m_pObj)) ||
        !ReadMemory(base, ManagerInterfaceSlot, managerInterface) || managerInterface < sizeof(uintptr_t) ||
        !MatchesVtable(managerInterface, base + ManagerInterfaceVtable)) {
        return {};
    }

    const auto manager = managerInterface - sizeof(uintptr_t);
    NativeArray prompts{};
    if (!MatchesVtable(manager, base + ManagerVtable) || !ReadMemory(manager, 0x38, prompts)) {
        return {};
    }

    PlayerItemUseState result;
    result.valid = true;
    const bool canReadVrMotion = vrMotionLayoutVerified.load(std::memory_order_acquire);
    if (vrMotionOnly && !canReadVrMotion) {
        return {};
    }
    if ((prompts.flags & InlineArray) != 0) {
        return (prompts.flags & 0xFF) == 0 ? result : PlayerItemUseState{};
    }
    if (prompts.end < prompts.begin || (prompts.end - prompts.begin) % sizeof(InteractionEntry) != 0) {
        return {};
    }
    const auto count = (prompts.end - prompts.begin) / sizeof(InteractionEntry);
    if (count > 128) {
        return {};
    }

    for (size_t i = 0; i < count; ++i) {
        InteractionEntry prompt{};
        if (!ReadMemory(prompts.begin, i * sizeof(prompt), prompt)) {
            return {};
        }
        if (prompt.selection >= 7 || prompt.hidden != 0 || prompt.accepted != 1 ||
            prompt.unadjustedTarget > 1 || !std::isfinite(prompt.elapsed) || prompt.elapsed <= 0.f ||
            !std::isfinite(prompt.target) || !MatchesVtable(prompt.action, base + SubactionVtable)) {
            continue;
        }
        const bool vrMotion = canReadVrMotion && HasVrMotionSource(manager, prompt);
        float target = VrMotionPromptDuration;
        if (!vrMotion) {
            if (vrMotionOnly || prompt.selection != 1 || prompt.inputHeld != 1) {
                continue;
            }
            target = prompt.target - (prompt.unadjustedTarget ? 0.f : 0.3f);
            uint8_t interruptible = 0;
            uint32_t type = 0;
            if (target <= 0.f || !ReadMemory(prompt.action, 0x178, interruptible) ||
                !ReadMemory(prompt.action, 0x184, type) ||
                (interruptible != 0 && (type == 0x04000000 || type == 0x10000000))) {
                continue;
            }
        }
        auto requiredItem = ReadRequiredItem(base, prompt.action);
        bool requiresKeywords = vrMotion && !requiredItem && HasKeywordRef(prompt.action, 0x140);
        NativeMotionProvider provider{};
        if (vrMotion && ((!requiredItem && !requiresKeywords) || wiggleHandLayoutVerified.load(std::memory_order_acquire))) {
            // The HUD reports the maximum over the action tree, so only a unique provider identifies its source.
            size_t remaining = 16;
            if (!FindUniqueMotionProvider(base, prompt.action, 4, remaining, provider)) {
                provider = {};
            }
        }
        if (provider.object && !requiredItem && !requiresKeywords) {
            if (provider.action != prompt.action) {
                requiredItem = ReadRequiredItem(base, provider.action);
                requiresKeywords = !requiredItem && HasKeywordRef(provider.action, 0x140);
            }
            if (!requiredItem && !requiresKeywords) {
                requiresKeywords = HasProviderItemKeywords(base, provider.object);
            }
        }
        if (!requiredItem && !requiresKeywords) {
            continue;
        }
        if (result.action != 0) {
            return {};
        }
        result.phase = PlayerItemUsePhase::Active;
        result.action = prompt.action;
        result.progress = std::min(prompt.elapsed, target) / target;
        result.requiredItem = requiredItem;
        result.hand = ReadWiggleHand(base, provider.object);
    }
    return result;
}
