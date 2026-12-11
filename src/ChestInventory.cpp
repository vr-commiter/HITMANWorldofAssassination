#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/Enums.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZObject.h>

#include "ChestInventory.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam), as used by the VR inventory entities.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr size_t HandInventoryOffset = 0x8C0;
constexpr size_t HolsterRequestOffset = 0x9BB;
constexpr uint32_t VrItemHolsterPin = 0x78819173;
constexpr uint32_t ItemOnHolsterPin = 0x7C343620;
constexpr uint32_t ItemHandStatePin = 0xA7457321;
constexpr uintptr_t RumbleControllersRva = 0x315CE28;
constexpr uintptr_t VrModeRva = 0x318B308;
constexpr uintptr_t VrDisabledRva = 0x30CE63F;
constexpr uint64_t InlineArrayFlag = uint64_t{1} << 62;

struct NativeHandInventory {
    uint32_t rightReach;
    uint32_t leftReach;
    int32_t hand;
    uint8_t active;
};

struct NativeRumbleControllers {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct NativeRumbleController {
    ZEntityRef entity;
    uintptr_t controller;
};

struct NativeVrMode {
    uint32_t mode;
    uint8_t enabled;
    uint8_t padding[2];
    uint8_t active;
    uint32_t unknown;
    uint32_t activeMode;
};

struct NativeHandItem {
    ZEntityRef entity;
    uintptr_t item;
};

static_assert(offsetof(NativeHandInventory, leftReach) == 4 && offsetof(NativeHandInventory, hand) == 8 &&
    offsetof(NativeHandInventory, active) == 12 && sizeof(NativeHandInventory) == 16);
static_assert(offsetof(NativeVrMode, activeMode) == 0xC && offsetof(NativeVrMode, active) == 7);
static_assert(static_cast<int32_t>(EHeroHand::Left) == 0 && static_cast<int32_t>(EHeroHand::Right) == 1);

std::atomic<bool> handInventoryLayoutVerified = false;
std::atomic<bool> inventoryReachLayoutVerified = false;
std::atomic<uintptr_t> chestStoreGameBase = 0;
std::atomic<bool> chestStoreItemPinVerified = false;
std::atomic<uintptr_t> handStatePinGameBase = 0;
std::atomic<uintptr_t> vrHandItemsGameBase = 0;

template<class T>
bool ReadMemory(uintptr_t base, size_t offset, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (base < 0x10000 || base > std::numeric_limits<uintptr_t>::max() - offset - sizeof(T)) {
        return false;
    }
    const auto address = base + offset;
    if (address % alignof(T) != 0) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
        &value, sizeof(T), &bytesRead) && bytesRead == sizeof(T);
}

template<size_t Size>
bool MatchesBytes(uintptr_t base, size_t rva, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(base, rva, actual) && actual == expected;
}

std::optional<std::array<ZEntityRef, 2>> ReadVrHandItems(uintptr_t player) {
    uintptr_t handController = 0;
    std::array<uintptr_t, 2> nativeHands{};
    if (!ReadMemory(player, 0x60, handController) || !ReadMemory(handController, 0x20, nativeHands)) {
        return std::nullopt;
    }
    std::array<ZEntityRef, 2> result;
    for (size_t side = 0; side < result.size(); ++side) {
        NativeHandItem hand{};
        if (!ReadMemory(nativeHands[1 - side], 0, hand) ||
            (hand.entity && (reinterpret_cast<uintptr_t>(hand.entity.GetEntity()) < 0x10000 || hand.item < 0x10000)) ||
            (!hand.entity && hand.item)) {
            return std::nullopt;
        }
        result[side] = hand.entity;
    }
    return result;
}

} // namespace

bool InitializeChestInventory() {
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

    constexpr auto openRight = std::to_array<uint8_t>({
        0xC7, 0x82, 0xC8, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x80, 0xBA, 0xCC, 0x08, 0x00, 0x00, 0x00, 0x75, 0x07, 0xC6, 0x82, 0xCC, 0x08, 0x00, 0x00, 0x01,
    });
    constexpr auto openLeft = std::to_array<uint8_t>({
        0xC7, 0x82, 0xC8, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x80, 0xBA, 0xCC, 0x08, 0x00, 0x00, 0x00, 0x75, 0x07, 0xC6, 0x82, 0xCC, 0x08, 0x00, 0x00, 0x01,
    });
    constexpr auto close = std::to_array<uint8_t>({
        0x80, 0xB8, 0xCC, 0x08, 0x00, 0x00, 0x00, 0x74, 0x07, 0xC6, 0x80, 0xCC, 0x08, 0x00, 0x00, 0x00,
    });
    const auto handInventoryVerified = MatchesBytes(base, 0x46B0B9, openRight) && MatchesBytes(base, 0x46B0E9, openLeft) &&
        MatchesBytes(base, 0x46B119, close);
    handInventoryLayoutVerified.store(handInventoryVerified, std::memory_order_release);

    constexpr auto reachRight = std::to_array<uint8_t>({ 0xC7, 0x80, 0xC0, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 });
    constexpr auto leaveRight = std::to_array<uint8_t>({ 0xC7, 0x80, 0xC0, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 });
    constexpr auto reachLeft = std::to_array<uint8_t>({ 0xC7, 0x80, 0xC4, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 });
    constexpr auto leaveLeft = std::to_array<uint8_t>({ 0xC7, 0x80, 0xC4, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 });
    constexpr auto testReachRequests = std::to_array<uint8_t>({
        0x83, 0xBB, 0xC0, 0x08, 0x00, 0x00, 0x02, 0x74, 0x12, 0x83, 0xBB, 0xC4, 0x08, 0x00, 0x00, 0x02,
    });
    const auto reachVerified = MatchesBytes(base, 0x538E47, reachRight) && MatchesBytes(base, 0x538E87, leaveRight) &&
        MatchesBytes(base, 0x538EC7, reachLeft) && MatchesBytes(base, 0x538F07, leaveLeft) &&
        MatchesBytes(base, 0x2FC2EE, testReachRequests);
    inventoryReachLayoutVerified.store(reachVerified, std::memory_order_release);
    constexpr auto storeRightChest = std::to_array<uint8_t>({0x41, 0xB0, 0x01, 0x41, 0x0F, 0xB6, 0xD0, 0xEB, 0x05});
    constexpr auto storeLeftChest = std::to_array<uint8_t>({
        0x41, 0xB0, 0x01, 0x33, 0xD2, 0x48, 0x8B, 0xCB, 0xE8, 0x63, 0x08, 0x00, 0x00,
    });
    constexpr auto preferPhysicalHolster = std::to_array<uint8_t>({
        0x40, 0x38, 0xAB, 0xBB, 0x09, 0x00, 0x00, 0x75, 0x2D, 0x40, 0x38, 0xAB, 0xBC, 0x09, 0x00, 0x00,
    });
    constexpr auto dispatchRumble = std::to_array<uint8_t>({0x48, 0x8D, 0x0D, 0x00, 0xAE, 0xE6, 0x02});
    constexpr auto readRumbleControllers = std::to_array<uint8_t>({0x48, 0x8D, 0x59, 0x08});
    constexpr auto emitRumblePin = std::to_array<uint8_t>({
        0x48, 0x8B, 0x0C, 0xF1, 0x4C, 0x8B, 0xC5, 0x41, 0x8B, 0xD6, 0xE8, 0xBD, 0x72, 0x2A, 0x00,
    });
    constexpr auto selectHolsterRumble = std::to_array<uint8_t>({0x8B, 0x15, 0x4F, 0xB6, 0x0A, 0x01});
    constexpr auto emitItemOnHolster = std::to_array<uint8_t>({
        0x8B, 0x15, 0xBE, 0xF3, 0x63, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0xE0, 0xB7, 0x83, 0x00,
    });
    const bool chestStoreVerified = reachVerified && MatchesBytes(base, 0x2FC309, storeRightChest) &&
        MatchesBytes(base, 0x2FC340, storeLeftChest) && MatchesBytes(base, 0x2FC2DC, preferPhysicalHolster);
    if (chestStoreVerified && MatchesBytes(base, 0x2F2019, dispatchRumble) &&
        MatchesBytes(base, 0xC977C0, readRumbleControllers) && MatchesBytes(base, 0xC97824, emitRumblePin) &&
        MatchesBytes(base, 0xC978CB, selectHolsterRumble)) {
        chestStoreGameBase.store(base, std::memory_order_release);
    }
    uint32_t onHolsterPin = 0;
    chestStoreItemPinVerified.store(chestStoreVerified && MatchesBytes(base, 0x703300, emitItemOnHolster) &&
        ReadMemory(base, 0x1D426C4, onHolsterPin) && onHolsterPin == ItemOnHolsterPin, std::memory_order_release);
    constexpr auto readVrMode = std::to_array<uint8_t>({
        0x80, 0x3D, 0x05, 0xEE, 0xE8, 0x02, 0x00, 0x0F, 0xB6, 0xF2, 0x48, 0x8B, 0xD9, 0x0F, 0x84, 0x8F, 0x06, 0x00,
        0x00, 0x80, 0x3D, 0x25, 0x21, 0xDD, 0x02, 0x00, 0x0F, 0x85, 0x82, 0x06, 0x00, 0x00, 0x8B, 0x05, 0xE2, 0xED,
        0xE8, 0x02, 0x83, 0xF8, 0x02, 0x75, 0x0B, 0x39, 0x05, 0xE3, 0xED, 0xE8, 0x02, 0x0F, 0x94, 0xC1,
        0xEB, 0x05, 0x85, 0xC0, 0x0F, 0x95, 0xC1, 0x84, 0xC9, 0x0F, 0x84, 0x5F, 0x06, 0x00, 0x00, 0x83,
        0xF8, 0x02, 0x75, 0x09, 0x0F, 0xB6, 0x05, 0xC0, 0xED, 0xE8, 0x02,
    });
    constexpr auto readPresentationHand = std::to_array<uint8_t>({
        0x48, 0x8B, 0x41, 0x60, 0x48, 0x8B, 0xD9, 0x0F, 0xB6, 0xF2, 0x41, 0x83, 0xF8, 0x01, 0x75, 0x06,
        0x4C, 0x8B, 0x40, 0x20, 0xEB, 0x04, 0x4C, 0x8B, 0x40, 0x28, 0x49, 0x8B, 0x00, 0x33, 0xFF,
        0x48, 0x89, 0x44, 0x24, 0x30, 0x49, 0x8B, 0x40, 0x08, 0x48, 0x89, 0x44, 0x24, 0x38,
    });
    if (MatchesBytes(base, 0x2FC500, readVrMode) && MatchesBytes(base, 0x2EAB5F, readPresentationHand)) {
        vrHandItemsGameBase.store(base, std::memory_order_release);
    }
    constexpr auto emitHandState = std::to_array<uint8_t>({
        0x8B, 0x15, 0x8E, 0x00, 0x64, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0x48, 0x8B, 0xC8, 0xE8, 0x41,
        0xC4, 0x83, 0x00,
    });
    constexpr auto assignPresentedItem = std::to_array<uint8_t>({
        0x49, 0x89, 0x00, 0x4C, 0x8B, 0xF9, 0x48, 0x8B, 0x42, 0x08, 0x49, 0x8B, 0xE9, 0x49, 0x89, 0x40, 0x08,
    });
    constexpr auto chooseLeftHandState = std::to_array<uint8_t>({
        0xC7, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    });
    constexpr auto chooseRightHandState = std::to_array<uint8_t>({
        0xC7, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    });
    uint32_t handStatePin = 0;
    if (MatchesBytes(base, 0x70269C, emitHandState) && MatchesBytes(base, 0xE1D168, assignPresentedItem) &&
        MatchesBytes(base, 0xE1D2F7, chooseLeftHandState) && MatchesBytes(base, 0xE1D307, chooseRightHandState) &&
        ReadMemory(base, 0x1D42730, handStatePin) && handStatePin == ItemHandStatePin) {
        handStatePinGameBase.store(base, std::memory_order_release);
    }
    return handInventoryVerified || reachVerified;
}

ChestInventoryState ReadChestInventory(const ZHitman5* player) {
    const bool handInventoryVerified = handInventoryLayoutVerified.load(std::memory_order_acquire);
    const bool reachVerified = inventoryReachLayoutVerified.load(std::memory_order_acquire);
    NativeHandInventory inventory{};
    if ((!handInventoryVerified && !reachVerified) ||
        !ReadMemory(reinterpret_cast<uintptr_t>(player), HandInventoryOffset, inventory)) {
        return {};
    }

    ChestInventoryState result;
    if (handInventoryVerified && inventory.active <= 1) {
        if (inventory.active == 0) {
            result.valid = true;
        } else if (inventory.hand == static_cast<int32_t>(EHeroHand::Left) ||
            inventory.hand == static_cast<int32_t>(EHeroHand::Right)) {
            result.valid = true;
            result.activeHand = static_cast<EHeroHand>(inventory.hand);
        }
    }
    if (reachVerified && inventory.leftReach <= 2 && inventory.rightReach <= 2) {
        result.reachValid = true;
        result.leftInReach = inventory.leftReach != 0;
        result.rightInReach = inventory.rightReach != 0;
    }
    const auto base = vrHandItemsGameBase.load(std::memory_order_acquire);
    NativeVrMode vr{};
    uint8_t disabled = 0;
    result.vrActive = base && ReadMemory(base, VrModeRva, vr) && ReadMemory(base, VrDisabledRva, disabled) &&
        vr.enabled != 0 && disabled == 0 && (vr.mode == 1 || (vr.mode == 2 && vr.activeMode == 2 && vr.active != 0));
    if (result.vrActive) {
        result.hands = ReadVrHandItems(reinterpret_cast<uintptr_t>(player));
    }
    return result;
}

bool IsVrChestStorePin(uint32_t pin) {
    return IsVrChestStoreItemPin(pin) ||
        (pin == VrItemHolsterPin && chestStoreGameBase.load(std::memory_order_acquire) != 0);
}

bool IsVrChestStoreItemPin(uint32_t pin) {
    return pin == ItemOnHolsterPin && chestStoreItemPinVerified.load(std::memory_order_acquire);
}

std::optional<int32_t> ReadVrChestHandState(uint32_t pin, const ZObjectRef& data) {
    if (pin != ItemHandStatePin) {
        return std::nullopt;
    }
    const auto base = handStatePinGameBase.load(std::memory_order_acquire);
    int32_t state = -1;
    if (!base || reinterpret_cast<uintptr_t>(data.GetTypeID()) != base + 0x462F3C0 ||
        !ReadMemory(reinterpret_cast<uintptr_t>(data.GetData()), 0, state) || state < 0 || state > 4) {
        return std::nullopt;
    }
    return state;
}

bool MatchesVrChestItem(const ZEntityRef& item, const ZEntityRef& other) {
    if (!item || !other) {
        return false;
    }
    if (item == other) {
        return true;
    }
    // The game's item pins resolve entity aliases before signaling.
    const auto canonical = [](const ZEntityRef& reference) {
        const auto slot = reinterpret_cast<uintptr_t>(reference.GetEntity()) + sizeof(uintptr_t);
        intptr_t encoded = 0;
        if (!ReadMemory(slot, 0, encoded)) {
            return uintptr_t{0};
        }
        return (encoded & 1) ? slot + (encoded >> 1) : slot;
    };
    const auto left = canonical(item);
    return left && left == canonical(other);
}

std::array<bool, 2> ReadVrChestRumbleRequests(const ZEntityRef& emitter, const ZHitman5* player) {
    const auto base = chestStoreGameBase.load(std::memory_order_acquire);
    const auto owner = reinterpret_cast<uintptr_t>(player);
    NativeHandInventory hand{};
    std::array<uint8_t, 2> holsterRequests{};
    if (!base || !emitter || !ReadMemory(owner, HandInventoryOffset, hand) ||
        !ReadMemory(owner, HolsterRequestOffset, holsterRequests)) {
        return {};
    }
    const std::array requested{hand.leftReach == 2 && holsterRequests[1] == 0,
        hand.rightReach == 2 && holsterRequests[0] == 0};
    if (!requested[0] && !requested[1]) {
        return {};
    }
    NativeRumbleControllers list{};
    if (!ReadMemory(base, RumbleControllersRva, list)) {
        return {};
    }
    const bool inlined = (list.flags & InlineArrayFlag) != 0;
    const auto begin = inlined ? base + RumbleControllersRva : list.begin;
    if (!inlined && (begin < 0x10000 || list.end < begin)) {
        return {};
    }
    const auto bytes = inlined ? (list.flags & 0xFF) * sizeof(NativeRumbleController) : list.end - begin;
    if (bytes % sizeof(NativeRumbleController) || bytes / sizeof(NativeRumbleController) > (inlined ? 1 : 64)) {
        return {};
    }
    for (size_t offset = 0; offset < bytes; offset += sizeof(NativeRumbleController)) {
        NativeRumbleController entry{};
        if (ReadMemory(begin, offset, entry) && entry.entity == emitter && entry.controller) {
            return requested;
        }
    }
    return {};
}
