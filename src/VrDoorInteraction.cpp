#include "VrDoorInteraction.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <utility>

#include <Glacier/Enums.h>
#include <Glacier/ZObject.h>

namespace {

// HITMAN3.exe 3.290.1.0 (Steam), shared by SingleDoor2 and DoubleDoor2.
constexpr uint32_t DoorOpenPin = 0xEABDD2D4;
constexpr uint32_t DoorClosePin = 0x434A3DA9;
constexpr uint32_t VrDoorPin = 0xDDA0DA1B;
constexpr uintptr_t SingleDoorType = 0x462AA48;
constexpr uintptr_t DoubleDoorType = 0x462A988;
constexpr uintptr_t VrDoorPayloadType = 0x462A940;
constexpr uintptr_t SingleDoorVtable = 0x1D6FCE0;
constexpr uintptr_t DoubleDoorVtable = 0x1D6FA58;
constexpr uintptr_t DoorPhaseOffset = 0x25C;
constexpr uint32_t OpeningPhase = 2;
constexpr uint32_t ClosingPhase = 3;
constexpr uint64_t DoorPinWindowMs = 80;

std::atomic<uintptr_t> gameBase = 0;

template<class T>
bool ReadMemory(uintptr_t address, T& value) {
    if (address < 0x10000 || address % alignof(T)) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value,
        sizeof(value), &bytesRead) && bytesRead == sizeof(value);
}

template<size_t Size>
bool MatchesBytes(uintptr_t address, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(address, actual) && actual == expected;
}

bool MatchesPin(uintptr_t address, uint32_t expected) {
    uint32_t pin = 0;
    return ReadMemory(address, pin) && pin == expected;
}

uintptr_t ReadDoorObject(uintptr_t base, const ZEntityRef& emitter) {
    const auto* type = emitter ? emitter->GetType() : nullptr;
    if (!type || !type->m_pInterfaceData) {
        return 0;
    }
    for (const auto& entry : *type->m_pInterfaceData) {
        const auto id = reinterpret_cast<uintptr_t>(entry.m_Type);
        if (id != base + SingleDoorType && id != base + DoubleDoorType) {
            continue;
        }
        const auto door = reinterpret_cast<uintptr_t>(emitter.m_pObj) + entry.m_nInterfaceOffset;
        uintptr_t vtable = 0;
        if (ReadMemory(door, vtable) && (vtable == base + SingleDoorVtable || vtable == base + DoubleDoorVtable)) {
            return door;
        }
    }
    return 0;
}

std::optional<EHeroHand> ReadHand(uintptr_t base, const ZObjectRef& data) {
    uint32_t side = 0;
    if (reinterpret_cast<uintptr_t>(data.GetTypeID()) != base + VrDoorPayloadType ||
        !ReadMemory(reinterpret_cast<uintptr_t>(data.GetData()), side) || side > 3) {
        return std::nullopt;
    }
    // ZVrDoorInteractionFork maps 0/1 to hands and 2/3 to the held-item variants.
    return (side & 1) == 0 ? EHeroHand::Left : EHeroHand::Right;
}

} // namespace

bool InitializeVrDoorInteraction() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    constexpr auto singleDoorType = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0xA1, 0x19, 0x48, 0x04});
    constexpr auto doubleDoorType = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0x01, 0x17, 0x48, 0x04});
    constexpr auto requirePlayerOpener = std::to_array<uint8_t>({
        0x48, 0x8D, 0x15, 0xBE, 0xF1, 0x46, 0x04, 0xE8, 0x39, 0xAD, 0xD5, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x57,
    });
    constexpr auto requirePlayerCloser = std::to_array<uint8_t>({
        0x48, 0x8D, 0x15, 0x1F, 0xEC, 0x46, 0x04, 0xE8, 0x9A, 0xA7, 0xD5, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x63,
    });
    constexpr auto emitOpen = std::to_array<uint8_t>({
        0x8B, 0x15, 0x05, 0x97, 0xB8, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0x23, 0x6A, 0xD8, 0x00,
    });
    constexpr auto emitClose = std::to_array<uint8_t>({
        0x8B, 0x15, 0x5E, 0x91, 0xB8, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0x78, 0x64, 0xD8, 0x00,
    });
    constexpr auto setOpening = std::to_array<uint8_t>({
        0xC7, 0x87, 0x5C, 0x02, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    });
    constexpr auto setClosing = std::to_array<uint8_t>({
        0xC7, 0x87, 0x5C, 0x02, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    });
    constexpr auto emitVrHand = std::to_array<uint8_t>({
        0x8B, 0x15, 0x34, 0xB7, 0xB8, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0x16, 0x8A, 0xD8, 0x00,
    });
    constexpr auto emitVrRightItem = std::to_array<uint8_t>({
        0x8B, 0x15, 0x09, 0xB2, 0xB8, 0x01, 0x4C, 0x8D, 0x45, 0x60, 0xE8, 0xEC, 0x84, 0xD8, 0x00,
    });
    constexpr auto emitVrLeftItem = std::to_array<uint8_t>({
        0x8B, 0x15, 0x22, 0xB1, 0xB8, 0x01, 0x4C, 0x8D, 0x45, 0x70, 0xE8, 0x05, 0x84, 0xD8, 0x00,
    });
    constexpr auto routeHands = std::to_array<uint8_t>({
        0x85, 0xD2, 0x74, 0x30, 0x83, 0xEA, 0x01, 0x74, 0x20, 0x83, 0xEA, 0x01, 0x74, 0x10, 0x83, 0xFA, 0x01,
    });
    const bool supported = ReadMemory(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew <= 0x1000 && ReadMemory(base + dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.FileHeader.TimeDateStamp == 0x6AD8CF7E && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        nt.OptionalHeader.SizeOfImage == 0x04A38000 && nt.OptionalHeader.CheckSum == 0x027F1591 &&
        MatchesBytes(base + 0x1A90A0, singleDoorType) && MatchesBytes(base + 0x1A9280, doubleDoorType) &&
        MatchesBytes(base + 0x1B808B, requirePlayerOpener) && MatchesBytes(base + 0x1B80BD, emitOpen) &&
        MatchesBytes(base + 0x1B8144, setOpening) && MatchesBytes(base + 0x1B862A, requirePlayerCloser) &&
        MatchesBytes(base + 0x1B8668, emitClose) && MatchesBytes(base + 0x1B86FC, setClosing) &&
        MatchesBytes(base + 0x1B60CA, emitVrHand) && MatchesBytes(base + 0x1B65F5, emitVrRightItem) &&
        MatchesBytes(base + 0x1B66DC, emitVrLeftItem) && MatchesBytes(base + 0x1BFD10, routeHands) &&
        MatchesPin(base + 0x1D417C8, DoorOpenPin) && MatchesPin(base + 0x1D417CC, DoorClosePin) &&
        MatchesPin(base + 0x1D41804, VrDoorPin) && MatchesPin(base + 0x1D41808, 0x17C6698D) &&
        MatchesPin(base + 0x1D4180C, 0x64C7C26D) && MatchesPin(base + 0x1D41810, 0x895D48C8) &&
        MatchesPin(base + 0x1D41814, 0x62EFEC53);
    gameBase.store(supported ? base : 0, std::memory_order_release);
    return supported;
}

bool IsVrDoorInteractionPin(uint32_t pin) {
    return (pin == DoorOpenPin || pin == DoorClosePin || pin == VrDoorPin) &&
        gameBase.load(std::memory_order_acquire) != 0;
}

std::optional<VrDoorInteraction> VrDoorObservation::Observe(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZEntityRef& localPlayer) {
    const auto base = gameBase.load(std::memory_order_acquire);
    if (!base || !emitter || !localPlayer) {
        return std::nullopt;
    }
    const auto now = GetTickCount64();
    const auto thread = GetCurrentThreadId();
    if (pin == DoorOpenPin || pin == DoorClosePin) {
        if (const auto door = ReadDoorObject(base, emitter)) {
            std::lock_guard lock(mutex_);
            const auto match = std::ranges::find_if(motions_, [&](const DoorSignal& signal) {
                return signal.door == emitter && signal.thread == thread;
            });
            const auto slot = match != motions_.end() ? match : std::ranges::min_element(motions_, {}, &DoorSignal::time);
            const auto action = pin == DoorOpenPin ? VrDoorAction::Open : VrDoorAction::Close;
            *slot = {emitter, localPlayer, now, thread, door, action};
        }
        return std::nullopt;
    }

    const auto hand = pin == VrDoorPin ? ReadHand(base, data) : std::nullopt;
    if (!hand) {
        return std::nullopt;
    }
    std::lock_guard lock(mutex_);
    const auto match = std::ranges::find_if(motions_, [&](const DoorSignal& signal) {
        return signal.door == emitter && signal.player == localPlayer && signal.thread == thread;
    });
    if (match == motions_.end()) {
        return std::nullopt;
    }
    // The door's motion pin precedes its state update. The hand pin follows on the same call stack.
    const auto motion = std::exchange(*match, {});
    const auto expectedPhase = motion.action == VrDoorAction::Open ? OpeningPhase : ClosingPhase;
    uint32_t phase = 0;
    if (now - motion.time > DoorPinWindowMs || !ReadMemory(motion.doorObject + DoorPhaseOffset, phase) ||
        phase != expectedPhase) {
        return std::nullopt;
    }
    return VrDoorInteraction{motion.action, *hand};
}

void VrDoorObservation::Reset() {
    std::lock_guard lock(mutex_);
    motions_ = {};
}
