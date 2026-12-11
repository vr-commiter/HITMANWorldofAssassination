#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

#include <Glacier/Enums.h>
#include <Glacier/ZInventory.h>
#include <Glacier/ZItem.h>

#include "HeldItems.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam). Validate the native reader before interpreting its slot layout.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uintptr_t InventoryVtableRva = 0x1E471B0;
constexpr uintptr_t InventorySlotsOffset = 0x48;
constexpr uintptr_t VrHolsterVtableRva = 0x1DF25D0;
constexpr uintptr_t VrAltHolsterOffset = 0x68;
constexpr uint32_t VrHolsterAttachPin = 0x26B1E084;
constexpr std::array<uintptr_t, 3> PrimaryHolsterOffsets{0x900, 0x8F0, 0x910};
constexpr std::array<uintptr_t, 2> SelectedHolsterOffsets{0x920, 0x930};
constexpr uintptr_t PendingHolsterOffset = 0x940;
constexpr uintptr_t HeroIKControllerVtableRva = 0x1ED3888;
constexpr uintptr_t VrBoneAnimatorVtableRva = 0x1ED3FD0;
constexpr uintptr_t CloseCombatItemVtableRva = 0x1E40A88;
constexpr size_t InventoryControllerIndex = 6;
constexpr uint64_t ArrayInlineFlag = uint64_t{1} << 62;

struct ArrayStorage {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct SlotStorage {
    EInventoryStorageType type;
    uint32_t padding;
    ArrayStorage groups;
    uint64_t trailing;
};

struct GroupStorage {
    uint64_t metadata;
    ArrayStorage items;
};

static_assert(sizeof(ArrayStorage) == 0x18 && offsetof(ArrayStorage, flags) == 0x10);
static_assert(sizeof(SlotStorage) == 0x28 && offsetof(SlotStorage, groups) == 0x08);
static_assert(sizeof(GroupStorage) == 0x20 && offsetof(GroupStorage, items) == 0x08);
static_assert(sizeof(TEntityRef<IItem>) == 0x10 && offsetof(TEntityRef<IItem>, m_pInterfaceRef) == 0x08);
static_assert(static_cast<int>(EInventoryStorageType::EIST_Bag) == 1);
static_assert(static_cast<int>(EInventoryStorageType::EIST_RightHand) == 2);
static_assert(static_cast<int>(EInventoryStorageType::EIST_LeftHand) == 3);
static_assert(static_cast<int>(EVRHolsterPosition::Left) == 0 && static_cast<int>(EVRHolsterPosition::Right) == 1 &&
    static_cast<int>(EVRHolsterPosition::Back) == 2 && static_cast<int>(EVRHolsterPosition::AltSlot) == 3);

std::atomic<uintptr_t> inventoryVtable = 0;
std::atomic<bool> chestStorageLayoutSupported = false;
std::atomic<uintptr_t> holsterVtable = 0;
std::atomic<bool> altHolsterLayoutSupported = false;
std::atomic<bool> selectedHolsterLayoutSupported = false;
std::atomic<bool> holsterAttachPinVerified = false;
std::atomic<uintptr_t> supportGripGameBase = 0;
std::atomic<uintptr_t> fiberWireItemGameBase = 0;

template<class T>
bool ReadMemory(uintptr_t address, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (address < 0x10000 || address % alignof(T) != 0 ||
        address > std::numeric_limits<uintptr_t>::max() - sizeof(T)) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                             &value, sizeof(T), &bytesRead) && bytesRead == sizeof(T);
}

struct ArrayView {
    uintptr_t data = 0;
    size_t size = 0;
    bool valid = false;
};

template<class T>
ArrayView ReadArray(uintptr_t address, size_t maxCount) {
    ArrayStorage storage{};
    if (!ReadMemory(address, storage)) {
        return {};
    }
    if (storage.flags & ArrayInlineFlag) {
        const size_t count = storage.flags & 0xFF;
        if (count > maxCount || count > offsetof(ArrayStorage, flags) / sizeof(T)) {
            return {};
        }
        return {address, count, true};
    }
    if (storage.begin == storage.end) {
        return {0, 0, true};
    }
    if (storage.begin < 0x10000 || storage.end < storage.begin || storage.begin % alignof(T) != 0) {
        return {};
    }
    const uintptr_t bytes = storage.end - storage.begin;
    if (bytes % sizeof(T) != 0 || bytes / sizeof(T) > maxCount) {
        return {};
    }
    return {storage.begin, bytes / sizeof(T), true};
}

bool IsValidItem(const TEntityRef<IItem>& item) {
    const auto entity = reinterpret_cast<uintptr_t>(item.m_entityRef.GetEntity());
    const auto itemInterface = reinterpret_cast<uintptr_t>(item.m_pInterfaceRef);
    return (entity == 0 && itemInterface == 0) ||
           (entity >= 0x10000 && itemInterface >= 0x10000 &&
            entity % alignof(uintptr_t) == 0 && itemInterface % alignof(uintptr_t) == 0);
}

bool ReadFirstItem(uintptr_t slot, TEntityRef<IItem>& item) {
    const auto groups = ReadArray<GroupStorage>(slot + offsetof(SlotStorage, groups), 32);
    if (!groups.valid || groups.size == 0) {
        return groups.valid;
    }

    const auto items = ReadArray<TEntityRef<IItem>>(groups.data + offsetof(GroupStorage, items), 32);
    if (!items.valid || items.size == 0) {
        return items.valid;
    }
    return ReadMemory(items.data, item) && IsValidItem(item);
}

bool AppendBackpackItems(uintptr_t slot, std::vector<ZEntityRef>& contents) {
    constexpr size_t MaxBackpackItems = 1024;
    const auto groups = ReadArray<GroupStorage>(slot + offsetof(SlotStorage, groups), 128);
    if (!groups.valid) {
        return false;
    }

    size_t entries = contents.size();
    for (size_t group = 0; group < groups.size; ++group) {
        const auto groupAddress = groups.data + group * sizeof(GroupStorage);
        const auto items = ReadArray<TEntityRef<IItem>>(groupAddress + offsetof(GroupStorage, items),
            MaxBackpackItems - entries);
        if (!items.valid) {
            return false;
        }
        entries += items.size;
        for (size_t index = 0; index < items.size; ++index) {
            TEntityRef<IItem> item;
            if (!ReadMemory(items.data + index * sizeof(item), item) || !IsValidItem(item)) {
                return false;
            }
            if (item.m_entityRef) {
                contents.push_back(item.m_entityRef);
            }
        }
    }
    return true;
}

using HolsterRef = TEntityRef<ZEntityImpl>;

bool ReadHolsterItem(const HolsterRef& holster, uintptr_t player, uintptr_t expectedVtable,
    EVRHolsterPosition& position, ZEntityRef& itemEntity) {
    const auto address = reinterpret_cast<uintptr_t>(holster.m_pInterfaceRef);
    uintptr_t vtable = 0;
    uintptr_t owner = 0;
    TEntityRef<IItem> item;
    if (!holster.m_entityRef ||
        !ReadMemory(address, vtable) || vtable != expectedVtable ||
        !ReadMemory(address + 0x20, owner) || owner != player ||
        !ReadMemory(address + 0x48, position) || position < EVRHolsterPosition::Left || position > EVRHolsterPosition::AltSlot ||
        !ReadMemory(address + 0xE0, item) || !IsValidItem(item)) {
        return false;
    }
    itemEntity = item.m_entityRef;
    return true;
}

void ReadVrHolsters(const ZHitman5* player, HeldItemSlots& result) {
    const auto expectedVtable = holsterVtable.load(std::memory_order_acquire);
    if (!expectedVtable) {
        return;
    }

    static_assert(HeldItemSlots::HolsterCount == 2 * (PrimaryHolsterOffsets.size() + SelectedHolsterOffsets.size()));
    const auto playerAddress = reinterpret_cast<uintptr_t>(player);
    const auto readSlot = [&](size_t index, uintptr_t address, std::optional<EVRHolsterPosition> expectedPosition,
        std::optional<EVRHolsterPosition> parentPosition = std::nullopt) {
        HolsterRef attacher;
        ZEntityRef item;
        EVRHolsterPosition position{};
        if (!ReadMemory(address, attacher) || !attacher.m_pInterfaceRef ||
            std::ranges::find(result.holsters, attacher.m_pInterfaceRef, &ObservedHolster::attacher) != result.holsters.end() ||
            !ReadHolsterItem(attacher, playerAddress, expectedVtable, position, item) ||
            (expectedPosition && position != *expectedPosition)) {
            return;
        }
        result.holsters[index] = {attacher.m_pInterfaceRef, item,
            position == EVRHolsterPosition::AltSlot ? parentPosition : std::optional(position)};
    };
    const auto readAlternate = [&](size_t index, size_t alternateIndex) {
        const auto& parent = result.holsters[index];
        if (parent.attacher) {
            readSlot(alternateIndex, reinterpret_cast<uintptr_t>(parent.attacher) + VrAltHolsterOffset,
                EVRHolsterPosition::AltSlot, parent.position);
        }
    };

    for (size_t index = 0; index < PrimaryHolsterOffsets.size(); ++index) {
        readSlot(index, playerAddress + PrimaryHolsterOffsets[index], static_cast<EVRHolsterPosition>(index));
    }
    const bool readAlternateSlots = altHolsterLayoutSupported.load(std::memory_order_relaxed);
    if (readAlternateSlots) {
        for (size_t index = 0; index < PrimaryHolsterOffsets.size(); ++index) {
            readAlternate(index, index + PrimaryHolsterOffsets.size());
        }
    }
    if (selectedHolsterLayoutSupported.load(std::memory_order_relaxed)) {
        constexpr size_t selectedStart = 2 * PrimaryHolsterOffsets.size();
        for (size_t index = 0; index < SelectedHolsterOffsets.size(); ++index) {
            readSlot(selectedStart + index, playerAddress + SelectedHolsterOffsets[index], std::nullopt);
        }
        if (readAlternateSlots) {
            for (size_t index = 0; index < SelectedHolsterOffsets.size(); ++index) {
                readAlternate(selectedStart + index, selectedStart + SelectedHolsterOffsets.size() + index);
            }
        }
    }
}

template<size_t Size>
bool MatchesBytes(uintptr_t address, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(address, actual) && actual == expected;
}

} // namespace

bool InitializeHeldItems() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadMemory(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 0x1000 ||
        !ReadMemory(base + dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.TimeDateStamp != GameTimestamp ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != GameImageSize || nt.OptionalHeader.CheckSum != GameChecksum) {
        return false;
    }

    constexpr auto readSlotTable = std::to_array<uint8_t>({
        0x4C, 0x8B, 0x49, 0x48, 0x45, 0x8B, 0xD8, 0x4C, 0x8B, 0xD2, 0x49, 0x8B, 0x49, 0x10,
    });
    constexpr auto selectSlot = std::to_array<uint8_t>({
        0x41, 0x83, 0xFB, 0x02, 0x41, 0x8B, 0xC8, 0x0F, 0x95, 0xC1, 0x83, 0xC1, 0x02,
        0x39, 0x08, 0x74, 0x0C, 0x48, 0x83, 0xC0, 0x28,
    });
    constexpr auto readGroupItem = std::to_array<uint8_t>({
        0x48, 0x8D, 0x48, 0x08, 0x48, 0x8B, 0x40, 0x18, 0x48, 0xC1, 0xE8, 0x3E,
        0xA8, 0x01, 0x75, 0x03, 0x48, 0x8B, 0x09, 0x48, 0x8B, 0x41, 0x08, 0x4C, 0x8B, 0x01,
    });
    const bool handLayoutSupported = MatchesBytes(base + 0x74EF60, readSlotTable) &&
        MatchesBytes(base + 0x74EF9B, selectSlot) && MatchesBytes(base + 0x74EFF5, readGroupItem);
    if (handLayoutSupported) {
        inventoryVtable.store(base + InventoryVtableRva, std::memory_order_release);
    }
    constexpr auto filterChestStorage = std::to_array<uint8_t>({
        0x8B, 0x03, 0x83, 0xC0, 0xFE, 0x83, 0xF8, 0x02, 0x76, 0x4E,
    });
    chestStorageLayoutSupported.store(handLayoutSupported && MatchesBytes(base + 0x74FF8D, filterChestStorage),
        std::memory_order_release);
    constexpr auto readSupportGripController = std::to_array<uint8_t>({
        0x48, 0x8B, 0x80, 0xC8, 0x0E, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x16,
        0x48, 0x8B, 0x40, 0x60, 0x48, 0x85, 0xC0, 0x74, 0x0D, 0x80, 0xB8, 0xD9, 0x00, 0x00, 0x00, 0x00,
    });
    constexpr auto constructIKController = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0x6E, 0x8B, 0x23, 0x01});
    constexpr auto constructVrBoneAnimator = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0xA4, 0x0E, 0x23, 0x01});
    constexpr auto acceptSupportGrip = std::to_array<uint8_t>({0x40, 0x88, 0xB9, 0xD9, 0x00, 0x00, 0x00});
    if (MatchesBytes(base + 0x4686E2, readSupportGripController) && MatchesBytes(base + 0xC9AD13, constructIKController) &&
        MatchesBytes(base + 0xCA3125, constructVrBoneAnimator) &&
        MatchesBytes(base + 0x5468AE, acceptSupportGrip)) {
        supportGripGameBase.store(base, std::memory_order_release);
    }
    constexpr auto readFiberWireFlag = std::to_array<uint8_t>({0x0F, 0xB6, 0x41, 0x58, 0xC3});
    if (MatchesBytes(base + 0x518510, readFiberWireFlag)) {
        fiberWireItemGameBase.store(base, std::memory_order_release);
    }

    constexpr auto registerBackHolster = std::to_array<uint8_t>({0x49, 0x89, 0xB8, 0x10, 0x09, 0x00, 0x00});
    constexpr auto registerRightHolster = std::to_array<uint8_t>({0x49, 0x89, 0xB8, 0xF0, 0x08, 0x00, 0x00});
    constexpr auto registerLeftHolster = std::to_array<uint8_t>({0x49, 0x89, 0xB8, 0x00, 0x09, 0x00, 0x00});
    constexpr auto attachHolsterItem = std::to_array<uint8_t>({0x48, 0x89, 0xB3, 0xE0, 0x00, 0x00, 0x00});
    constexpr auto detachHolsterItem = std::to_array<uint8_t>({
        0x48, 0x89, 0x86, 0xE0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x86, 0xE8, 0x00, 0x00, 0x00,
    });
    constexpr auto forwardToAltHolster = std::to_array<uint8_t>({
        0x48, 0x83, 0xBB, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x74, 0x09, 0x48, 0x8B, 0x4B, 0x70, 0x48, 0x85, 0xC9,
    });
    constexpr auto registerRightAttachPoint = std::to_array<uint8_t>({
        0x48, 0x89, 0xB9, 0x20, 0x09, 0x00, 0x00, 0x48, 0x8B, 0x7C, 0x24, 0x38, 0x48, 0x89, 0x81, 0x28, 0x09, 0x00, 0x00,
    });
    constexpr auto registerLeftAttachPoint = std::to_array<uint8_t>({
        0x48, 0x89, 0xB9, 0x30, 0x09, 0x00, 0x00, 0x48, 0x8B, 0x7C, 0x24, 0x38, 0x48, 0x89, 0x81, 0x38, 0x09, 0x00, 0x00,
    });
    constexpr auto readAttachPoint = std::to_array<uint8_t>({
        0x48, 0x83, 0xF0, 0x01, 0x48, 0x05, 0x92, 0x00, 0x00, 0x00, 0x48, 0x03, 0xC0,
        0x4D, 0x8B, 0x6C, 0xC4, 0x08, 0x49, 0x8B, 0x04, 0xC4,
    });
    constexpr auto signalAttachment = std::to_array<uint8_t>({
        0x8B, 0x15, 0xE1, 0x8A, 0x8D, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20,
        0x48, 0x8B, 0xC8, 0xE8, 0xCC, 0x57, 0xAD, 0x00,
    });
    constexpr auto completeDirectAttachment = std::to_array<uint8_t>({
        0xE8, 0x86, 0xBE, 0x16, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00,
        0x49, 0x89, 0xB4, 0x24, 0x40, 0x09, 0x00, 0x00, 0x49, 0x89, 0xB4, 0x24, 0x48, 0x09, 0x00, 0x00,
    });
    constexpr auto selectDirectAttachment = std::to_array<uint8_t>({
        0x48, 0x8B, 0x45, 0xD7, 0x49, 0x89, 0x84, 0x24, 0x40, 0x09, 0x00, 0x00,
        0x4D, 0x89, 0xAC, 0x24, 0x48, 0x09, 0x00, 0x00,
    });
    if (MatchesBytes(base + 0x469034, registerBackHolster) && MatchesBytes(base + 0x46904D, registerRightHolster) &&
        MatchesBytes(base + 0x469066, registerLeftHolster) && MatchesBytes(base + 0x4693F5, attachHolsterItem) &&
        MatchesBytes(base + 0x469A0F, detachHolsterItem)) {
        altHolsterLayoutSupported.store(MatchesBytes(base + 0x4693B7, forwardToAltHolster), std::memory_order_relaxed);
        selectedHolsterLayoutSupported.store(MatchesBytes(base + 0x46920F, registerRightAttachPoint) &&
            MatchesBytes(base + 0x46926F, registerLeftAttachPoint) && MatchesBytes(base + 0x2FCC12, readAttachPoint),
            std::memory_order_relaxed);
        holsterAttachPinVerified.store(MatchesBytes(base + 0x469311, signalAttachment) &&
            MatchesBytes(base + 0x2FD393, selectDirectAttachment) &&
            MatchesBytes(base + 0x2FD445, completeDirectAttachment) &&
            MatchesBytes(base + 0x1D41DF8, std::to_array<uint8_t>({0x84, 0xE0, 0xB1, 0x26})), std::memory_order_relaxed);
        holsterVtable.store(base + VrHolsterVtableRva, std::memory_order_release);
    }
    return handLayoutSupported;
}

namespace {

HeldItemSlots ReadInventoryItems(const ZHitman5* player, bool includeBackpack) {
    const auto expectedVtable = inventoryVtable.load(std::memory_order_acquire);
    if (!expectedVtable || !player) {
        return {};
    }

    TEntityRef<ZCharacter> character;
    TEntityRef<ZCharacterSubcontrollerContainer> container;
    if (!ReadMemory(reinterpret_cast<uintptr_t>(&player->m_pCharacter), character) || !character.m_pInterfaceRef ||
        !ReadMemory(reinterpret_cast<uintptr_t>(&character.m_pInterfaceRef->m_rSubcontrollerContainer), container) ||
        !container.m_pInterfaceRef) {
        return {};
    }

    using ControllerRef = TEntityRef<ZCharacterSubcontroller>;
    const auto controllers = ReadArray<ControllerRef>(
        reinterpret_cast<uintptr_t>(&container.m_pInterfaceRef->m_aReferencedControllers), 64);
    ControllerRef controller;
    if (!controllers.valid || controllers.size <= InventoryControllerIndex ||
        !ReadMemory(controllers.data + InventoryControllerIndex * sizeof(ControllerRef), controller) ||
        !controller.m_pInterfaceRef) {
        return {};
    }

    const auto inventory = reinterpret_cast<uintptr_t>(controller.m_pInterfaceRef);
    uintptr_t vtable = 0;
    uintptr_t slotTable = 0;
    if (!ReadMemory(inventory, vtable) || vtable != expectedVtable ||
        !ReadMemory(inventory + InventorySlotsOffset, slotTable)) {
        return {};
    }

    const auto slots = ReadArray<SlotStorage>(slotTable, 32);
    if (!slots.valid) {
        return {};
    }

    TEntityRef<IItem> left;
    TEntityRef<IItem> right;
    HeldItemSlots result;
    bool foundLeft = false;
    bool foundRight = false;
    bool validLeft = false;
    bool validRight = false;
    bool foundBackpack = false;
    bool validBackpack = includeBackpack;
    const bool readOtherStorage = includeBackpack && chestStorageLayoutSupported.load(std::memory_order_acquire);
    for (size_t index = 0; index < slots.size; ++index) {
        const uintptr_t slot = slots.data + index * sizeof(SlotStorage);
        EInventoryStorageType type{};
        if (!ReadMemory(slot, type)) {
            validBackpack = false;
            break;
        }
        if (type == EInventoryStorageType::EIST_LeftHand && !foundLeft) {
            foundLeft = true;
            validLeft = ReadFirstItem(slot, left);
        } else if (type == EInventoryStorageType::EIST_RightHand && !foundRight) {
            foundRight = true;
            validRight = ReadFirstItem(slot, right);
        } else if (validBackpack) {
            const bool bag = type == EInventoryStorageType::EIST_Bag;
            const bool otherStorage = readOtherStorage && (type == EInventoryStorageType::EIST_Support ||
                type == EInventoryStorageType::EIST_Quest || type == EInventoryStorageType::EIST_Temporary);
            if (bag || otherStorage) {
                foundBackpack |= bag;
                validBackpack = AppendBackpackItems(slot, result.backpackItems);
            }
        }
        if (foundLeft && foundRight && (!validBackpack || (foundBackpack && !readOtherStorage))) {
            break;
        }
    }

    result.backpackValid = foundBackpack && validBackpack;
    if (!result.backpackValid) {
        result.backpackItems.clear();
    }
    if (validLeft && validRight) {
        result.left = left.m_pInterfaceRef;
        result.right = right.m_pInterfaceRef;
        result.leftEntity = left.m_entityRef;
        result.rightEntity = right.m_entityRef;
        result.valid = true;
    }
    return result;
}

} // namespace

HeldItemSlots ReadHeldItems(const ZHitman5* player, bool includeHolsters, bool includeBackpack) {
    auto result = ReadInventoryItems(player, includeBackpack);
    if (includeHolsters && player) {
        ReadVrHolsters(player, result);
    }
    return result;
}

bool IsVrHolsterAttachPin(uint32_t pin) {
    return pin == VrHolsterAttachPin && holsterAttachPinVerified.load(std::memory_order_relaxed);
}

VrHolsterAttachment ReadVrHolsterAttachment(const ZEntityRef& emitter, const ZHitman5* player) {
    VrHolsterAttachment result;
    const auto vtable = holsterVtable.load(std::memory_order_acquire);
    if (!player || !vtable) {
        return result;
    }
    const auto owner = reinterpret_cast<uintptr_t>(player);
    constexpr std::array offsets{PendingHolsterOffset, PrimaryHolsterOffsets[0], PrimaryHolsterOffsets[1],
        PrimaryHolsterOffsets[2], SelectedHolsterOffsets[0], SelectedHolsterOffsets[1]};
    HolsterRef pending;
    ReadMemory(owner + PendingHolsterOffset, pending);
    HolsterRef attacher;
    EVRHolsterPosition position{};
    ZEntityRef item;
    const auto readEmitter = [&](const HolsterRef& candidate) {
        if (candidate.m_entityRef != emitter || !ReadHolsterItem(candidate, owner, vtable, position, item)) {
            return false;
        }
        attacher = candidate;
        return true;
    };
    HolsterRef direct;
    direct.m_entityRef = emitter;
    direct.m_pInterfaceRef = emitter.GetEntity();
    if (!readEmitter(direct) && !readEmitter(pending)) {
        // A pin's entity reference can belong to an outer aspect rather than the concrete attacher.
        if (!std::ranges::any_of(offsets, [&](uintptr_t offset) {
            HolsterRef parent;
            HolsterRef alternate;
            EVRHolsterPosition parentPosition{};
            ZEntityRef parentItem;
            return ReadMemory(owner + offset, parent) && (readEmitter(parent) ||
                (ReadHolsterItem(parent, owner, vtable, parentPosition, parentItem) &&
                    ReadMemory(reinterpret_cast<uintptr_t>(parent.m_pInterfaceRef) + VrAltHolsterOffset, alternate) &&
                    readEmitter(alternate)));
        })) {
            return result;
        }
    }
    const auto isDestination = [&](const HolsterRef& candidate) {
        return pending.m_pInterfaceRef == candidate.m_pInterfaceRef && pending.m_entityRef == candidate.m_entityRef;
    };
    result.transferDestination = isDestination(attacher);

    if (position == EVRHolsterPosition::AltSlot) {
        // An alternate inherits its physical position from its owner's main attacher.
        for (const auto offset : offsets) {
            HolsterRef parent;
            HolsterRef alternate;
            ZEntityRef parentItem;
            EVRHolsterPosition parentPosition{};
            if (ReadMemory(owner + offset, parent) && ReadHolsterItem(parent, owner, vtable, parentPosition, parentItem) &&
                parentPosition != EVRHolsterPosition::AltSlot &&
                ReadMemory(reinterpret_cast<uintptr_t>(parent.m_pInterfaceRef) + VrAltHolsterOffset, alternate) &&
                alternate.m_pInterfaceRef == attacher.m_pInterfaceRef && alternate.m_entityRef == emitter) {
                result.slots[0] = {attacher.m_pInterfaceRef, item, parentPosition};
                result.transferDestination |= isDestination(parent);
                break;
            }
        }
        return result;
    }

    result.slots[0] = {attacher.m_pInterfaceRef, item, position};
    // A direct transfer can attach to the alternate but emit OnAttach on the main attacher.
    HolsterRef alternate;
    EVRHolsterPosition alternatePosition{};
    ZEntityRef alternateItem;
    if (altHolsterLayoutSupported.load(std::memory_order_relaxed) &&
        ReadMemory(reinterpret_cast<uintptr_t>(attacher.m_pInterfaceRef) + VrAltHolsterOffset, alternate) &&
        ReadHolsterItem(alternate, owner, vtable, alternatePosition, alternateItem) &&
        alternatePosition == EVRHolsterPosition::AltSlot && alternateItem != item) {
        result.slots[1] = {alternate.m_pInterfaceRef, alternateItem, position};
    }
    return result;
}

bool HasVrWeaponSupportGrip(const ZHitman5* player) {
    const auto base = supportGripGameBase.load(std::memory_order_acquire);
    uintptr_t controller = 0;
    uintptr_t animator = 0;
    uintptr_t vtable = 0;
    uint8_t gripped = 0;
    return base && ReadMemory(reinterpret_cast<uintptr_t>(player) + 0xEC8, controller) &&
        ReadMemory(controller, vtable) && vtable == base + HeroIKControllerVtableRva &&
        ReadMemory(controller + 0x60, animator) && ReadMemory(animator, vtable) &&
        vtable == base + VrBoneAnimatorVtableRva && ReadMemory(animator + 0xD9, gripped) && gripped == 1;
}

bool IsVrFiberWireItem(const IItem* item) {
    const auto base = fiberWireItemGameBase.load(std::memory_order_acquire);
    const auto address = reinterpret_cast<uintptr_t>(item);
    uintptr_t vtable = 0;
    uint8_t fiberWire = 0;
    // This IItem subobject starts at +0x20; the native IItemWeapon flag lives at concrete +0x558.
    return base && ReadMemory(address, vtable) && vtable == base + CloseCombatItemVtableRva &&
        ReadMemory(address + 0x538, fiberWire) && fiberWire == 1;
}
