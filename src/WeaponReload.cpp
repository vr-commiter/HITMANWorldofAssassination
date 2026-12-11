#include "WeaponReload.h"

#include <Windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <limits>

#include <Glacier/ZItem.h>
#include <Glacier/ZObject.h>

#include "HeldItems.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam), ZHM5Reload's accepted clip and slide actions.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uint32_t MagazineEjectedPin = 0x26254AB6; // VR_ClipEject
constexpr uint32_t SpawnedClipPin = 0x37245364; // Weapon output after dispatching SpawnClip
constexpr uint32_t MagazineInsertedPin = 0xA2E9A8D7; // VR_ClipInserted
constexpr uint32_t SlideBackPin = 0x3CE445B6; // VR_SlideBack
constexpr uintptr_t WeaponAudioSetupOffset = 0x5A0;
constexpr uintptr_t WeaponAudioVtable = 0x1DD5750;
constexpr uint32_t InterpolationPin = 0x316FFC9A; // OnInterpolationTime
constexpr uint32_t MotionCompletePin = 0xBF19A265; // OnCompleted
constexpr uint32_t AmmoSlotTakePin = 0x7C3EF7BE; // ClipInsert (prepare alignment after taking a clip)
constexpr uint32_t AmmoSlotCancelPin = 0x7C1405CC; // OnCancelled on the clip alignment action
constexpr uintptr_t ReloadVtable = 0x1E02370; // ZHM5Reload
constexpr uintptr_t WeaponVtable = 0x1E3E6F8;
constexpr uintptr_t FloatPinInvoker = 0xA97D0;
constexpr uintptr_t VoidPinInvoker = 0x907D0;
constexpr uintptr_t ForwardedPinPayload = 0x2379910;
constexpr uintptr_t InsertHandler = 0x4E7DF0;
constexpr uintptr_t DropClipHandler = 0x4E7F40;
constexpr uintptr_t RackProgressHandler = 0x4E8190;
constexpr uintptr_t RackCompleteHandler = 0x4E8F90;
constexpr uintptr_t PressCheckProgressHandler = 0x4E8D70;
constexpr size_t WeaponTypeOffset = 0x524;
constexpr size_t WeaponChamberOffset = 0x964;
constexpr int32_t ShotgunWeaponType = 7;
constexpr size_t ReloadOwnerOffset = 0x20;
constexpr size_t ReloadWeaponOffset = 0x28;
constexpr size_t ReloadCheckWeaponOffset = 0x38;
constexpr size_t ReloadMaxSlideTravelOffset = 0x454;
constexpr float FullSlideTolerance = 1.f / 4096.f;
constexpr size_t MaxOutputBindings = 128;
constexpr uint64_t InlineArrayFlag = uint64_t{1} << 62;

std::atomic<uintptr_t> gameBase = 0;
std::atomic<bool> motionLayoutVerified = false;
std::atomic<bool> ammoSlotLayoutVerified = false;
std::atomic<bool> ammoSlotReturnVerified = false;

struct OutputBinding {
    int64_t targetOffset;
    uintptr_t handler;
    uintptr_t argumentType;
    uintptr_t argument;
    uint32_t pin;
};

struct PinHandler {
    uintptr_t invoke;
    uintptr_t member;
    int32_t memberOffset;
};

struct NativeArray {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct ArrayRange {
    uintptr_t begin;
    size_t count;
};

struct NativeItemRef {
    uintptr_t ref;
    uintptr_t object;
};

struct AmmoSlotSelection {
    uintptr_t selectorRva;
    uint16_t itemOffset;
};

constexpr std::array<AmmoSlotSelection, 6> AmmoSlotSelections{{
    {0x4E79E8, 0x0F0}, {0x4E7AA2, 0x3C0}, {0x4E7B2B, 0x330},
    {0x4E7BB4, 0x2A0}, {0x4E7C59, 0x180}, {0x4E7CF6, 0x210},
}};

static_assert(sizeof(OutputBinding) == 0x28 && offsetof(OutputBinding, pin) == 0x20);
static_assert(offsetof(PinHandler, memberOffset) == 0x10 && offsetof(ZEntityType, m_pOutputPins) == 0x40);

template<class T>
bool ReadMemory(uintptr_t address, T& value) {
    if (address < 0x10000 || address % alignof(T)) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value,
        sizeof(value), &bytesRead) && bytesRead == sizeof(value);
}

template<class T>
bool Matches(uintptr_t address, const T& expected) {
    T actual{};
    return ReadMemory(address, actual) && actual == expected;
}

uintptr_t AddOffset(uintptr_t address, int64_t offset) {
    if (offset >= 0) {
        const auto distance = static_cast<uint64_t>(offset);
        return address <= std::numeric_limits<uintptr_t>::max() - distance ? address + distance : 0;
    }
    const auto distance = static_cast<uint64_t>(-(offset + 1)) + 1;
    return address >= distance ? address - distance : 0;
}

ZEntityRef ReadNativeEntityRef(uintptr_t object) {
    const auto slot = AddOffset(object, sizeof(uintptr_t));
    uintptr_t type = 0;
    if (!ReadMemory(slot, type) || !type) {
        return {};
    }
    const auto canonical = (type & 1) == 0 ? slot : AddOffset(slot, static_cast<int64_t>(type) >> 1);
    if (!ReadMemory(canonical, type) || type < 0x10000 || type % alignof(ZEntityType) != 0) {
        return {};
    }
    return ZEntityRef(reinterpret_cast<ZEntityType**>(canonical));
}

bool HasAmmoSlotSelectors(uintptr_t base) {
    for (const auto [selectorRva, itemOffset] : AmmoSlotSelections) {
        const uint8_t low = static_cast<uint8_t>(itemOffset);
        const uint8_t high = static_cast<uint8_t>(itemOffset >> 8);
        const auto interfaceOffset = itemOffset + sizeof(uintptr_t);
        const auto selection = std::to_array<uint8_t>({
            0x48, 0x8B, 0x87, low, high, 0x00, 0x00, 0x48, 0x89, 0x03,
            0x48, 0x8B, 0x87, static_cast<uint8_t>(interfaceOffset), static_cast<uint8_t>(interfaceOffset >> 8),
            0x00, 0x00, 0x48, 0x89, 0x43, 0x08,
        });
        if (!Matches(base + selectorRva, selection)) {
            return false;
        }
    }
    return true;
}

std::optional<ArrayRange> ReadOutputBindings(uintptr_t emitterRef) {
    uintptr_t type = 0;
    uintptr_t pins = 0;
    NativeArray array{};
    if (!ReadMemory(emitterRef, type) || !type || !ReadMemory(type + offsetof(ZEntityType, m_pOutputPins), pins) ||
        !ReadMemory(pins, array)) {
        return {};
    }
    if ((array.flags & InlineArrayFlag) != 0) {
        const auto count = array.flags & 0xFF;
        return count <= offsetof(NativeArray, flags) / sizeof(OutputBinding)
            ? std::optional(ArrayRange{pins, count}) : std::nullopt;
    }
    if (array.end < array.begin || (array.end - array.begin) % sizeof(OutputBinding) != 0) {
        return {};
    }
    const auto count = (array.end - array.begin) / sizeof(OutputBinding);
    return count <= MaxOutputBindings ? std::optional(ArrayRange{array.begin, count}) : std::nullopt;
}

} // namespace

bool InitializeWeaponReload() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    // ClipEject follows the native eligibility checks, ClipInserted follows accepted insertion, and SlideBack marks full travel.
    constexpr auto clipEject = std::to_array<uint8_t>({
        0x48, 0x8B, 0x81, 0xA8, 0x05, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x12, 0x8B, 0x15, 0x1C, 0xB0, 0x85, 0x01,
        0x48, 0x8B, 0xC8, 0xE8, 0xA4, 0x39, 0xA5, 0x00,
    });
    constexpr auto clipInserted = std::to_array<uint8_t>({
        0x48, 0x8B, 0x89, 0xA8, 0x05, 0x00, 0x00, 0x48, 0x85, 0xC9, 0x74, 0x0B, 0x8B, 0x15, 0x9F, 0x9B, 0x85, 0x01,
        0xE8, 0x1E, 0x25, 0xA5, 0x00,
    });
    constexpr auto slideBack = std::to_array<uint8_t>({
        0x48, 0x8B, 0x81, 0xA8, 0x05, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x12, 0x8B, 0x15, 0xC4, 0x8C, 0x85, 0x01,
        0x48, 0x8B, 0xC8, 0xE8, 0x34, 0x16, 0xA5, 0x00,
    });
    constexpr auto fullTravel = std::to_array<uint8_t>({0x48, 0x83, 0xC1, 0x28, 0xE8, 0xD1, 0x0B, 0x00, 0x00});
    constexpr auto emitAfterSpawnClip = std::to_array<uint8_t>({
        0x8B, 0x15, 0xEF, 0x11, 0x63, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0x29, 0xD5, 0x82, 0x00,
    });
    constexpr auto normalizeEntityRef = std::to_array<uint8_t>({
        0x48, 0x83, 0xC1, 0x08, 0xF6, 0x01, 0x01, 0x74, 0x10, 0x48, 0x8B, 0x01, 0x48, 0xD1, 0xF8, 0x48, 0x03, 0xC1,
    });
    constexpr auto weaponCtor = std::to_array<uint8_t>({0x48, 0x8D, 0x0D, 0x10, 0x2B, 0x73, 0x01, 0x48, 0x89, 0x0B});
    const bool verified = ReadMemory(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew <= 0x1000 && ReadMemory(base + dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && nt.FileHeader.TimeDateStamp == GameTimestamp &&
        nt.OptionalHeader.SizeOfImage == GameImageSize && nt.OptionalHeader.CheckSum == GameChecksum &&
        Matches(base + 0x4E6A62, clipEject) && Matches(base + 0x4E7EEB, clipInserted) && Matches(base + 0x4E8DD2, slideBack) &&
        Matches(base + 0x4E81E6, fullTravel) && Matches(base + 0x1E3EF40, WeaponAudioSetupOffset) &&
        Matches(base + 0x7115B7, emitAfterSpawnClip) && Matches(base + 0xF3A250, normalizeEntityRef) &&
        Matches(base + 0x70BBE1, weaponCtor) &&
        Matches(base + 0x1D41A90, MagazineEjectedPin) && Matches(base + 0x1D41A9C, MagazineInsertedPin) &&
        Matches(base + 0x1D41AA8, SlideBackPin) && Matches(base + 0x1D427AC, SpawnedClipPin);
    constexpr auto bindingDispatch = std::to_array<uint8_t>({
        0x48, 0x8B, 0x57, 0xF8, 0x48, 0x8B, 0x4F, 0x08, 0x49, 0x03, 0xD6, 0x48, 0x3B, 0xCE, 0x74, 0x15,
    });
    constexpr auto insertBinding = std::to_array<uint8_t>({
        0x48, 0x8D, 0x05, 0x2E, 0xD6, 0x2A, 0x00, 0x4C, 0x89, 0x05, 0xB7, 0xD1, 0x17, 0x02,
        0x48, 0x89, 0x05, 0xE0, 0xD1, 0x17, 0x02,
    });
    constexpr auto rackBindings = std::to_array<uint8_t>({
        0x48, 0x8D, 0x05, 0x8F, 0xD9, 0x2A, 0x00, 0x48, 0x89, 0x05, 0x48, 0xD2, 0x17, 0x02,
        0x48, 0x8D, 0x05, 0x81, 0xE7, 0x2A, 0x00, 0x48, 0x89, 0x05, 0x62, 0xD2, 0x17, 0x02,
    });
    constexpr auto readOwner = std::to_array<uint8_t>({0x48, 0x8B, 0x51, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x85, 0xD2});
    constexpr auto lastTravel = std::to_array<uint8_t>({0xF3, 0x0F, 0x10, 0x81, 0x54, 0x04, 0x00, 0x00});
    constexpr auto readShotgunWeaponType = std::to_array<uint8_t>({0x83, 0x79, 0x1C, 0x07, 0x0F, 0x94, 0xC0, 0xC3});
    constexpr auto readPressCheckWeapon = std::to_array<uint8_t>({0x48, 0x8B, 0x49, 0x40, 0x0F, 0x28, 0xF1, 0x48, 0x85, 0xC9, 0x74, 0x1F});
    constexpr auto readChamber = std::to_array<uint8_t>({0x80, 0xB9, 0x5C, 0x04, 0x00, 0x00, 0x00, 0x75, 0x0C,
        0x80, 0xB9, 0x5D, 0x04, 0x00, 0x00, 0x00});
    constexpr auto giveClipToHand = std::to_array<uint8_t>({
        0x48, 0x8B, 0x4B, 0x20, 0x48, 0x8D, 0x54, 0x24, 0x40, 0x44, 0x0F, 0xB6, 0xCF, 0x41, 0xB0, 0x01,
        0xE8, 0xFA, 0x33, 0xE0, 0xFF,
    });
    constexpr auto prepareClipInsertion = std::to_array<uint8_t>({
        0x8B, 0x15, 0x5A, 0xA6, 0x85, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0xC8, 0x71, 0xA5, 0x00,
    });
    constexpr auto cancelAlignment = std::to_array<uint8_t>({
        0x8B, 0x15, 0x89, 0x68, 0x81, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0x48, 0x8B, 0xC8,
        0xE8, 0xDC, 0x31, 0xA1, 0x00,
    });
    constexpr auto dropClip = std::to_array<uint8_t>({0xE9, 0x8B, 0x34, 0x00, 0x00});
    motionLayoutVerified.store(verified && Matches(base + 0xF3EB80, bindingDispatch) &&
        Matches(base + 0x23A7BB, insertBinding) && Matches(base + 0x23A7FA, rackBindings) &&
        Matches(base + 0x4E9166, readOwner) && Matches(base + 0x4E81C6, lastTravel) &&
        Matches(base + 0x70F630, readShotgunWeaponType) &&
        Matches(base + 0x4E8D7E, readPressCheckWeapon) && Matches(base + 0x70B280, readChamber) &&
        Matches(base + 0x1FB8EAC, FullSlideTolerance) &&
        Matches(base + 0x1D421A8, InterpolationPin) && Matches(base + 0x1D4218C, MotionCompletePin),
        std::memory_order_release);
    gameBase.store(verified ? base : 0, std::memory_order_release);
    ammoSlotLayoutVerified.store(verified && Matches(base + 0x4E7841, giveClipToHand) &&
        Matches(base + 0x4E7918, prepareClipInsertion) && Matches(base + 0x1D41F78, AmmoSlotTakePin) &&
        HasAmmoSlotSelectors(base), std::memory_order_release);
    ammoSlotReturnVerified.store(ammoSlotLayoutVerified.load(std::memory_order_relaxed) &&
        Matches(base + 0xF3EB80, bindingDispatch) && Matches(base + 0x52B901, cancelAlignment) &&
        Matches(base + 0x1D42190, AmmoSlotCancelPin) && Matches(base + DropClipHandler, dropClip),
        std::memory_order_release);
    return verified;
}

ZEntityRef GetReloadWeaponRef(const ZHM5ItemWeapon& weapon) {
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto object = reinterpret_cast<uintptr_t>(&weapon);
    return base && Matches(object, base + WeaponVtable) ? ReadNativeEntityRef(object) : ZEntityRef{};
}

std::optional<WeaponReloadPin> ReadWeaponReloadSignal(uint32_t pinId) {
    if (!gameBase.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    switch (pinId) {
        case MagazineEjectedPin:
            return WeaponReloadPin{WeaponReloadSignal::MagazineEjected, "VR_ClipEject"};
        case SpawnedClipPin:
            return WeaponReloadPin{WeaponReloadSignal::MagazineEjected, "OnSpawnClip", true};
        case MagazineInsertedPin:
            return WeaponReloadPin{WeaponReloadSignal::MagazineInserted, "VR_ClipInserted"};
        case SlideBackPin:
            return WeaponReloadPin{WeaponReloadSignal::WeaponRacked, "VR_SlideBack"};
        default:
            return std::nullopt;
    }
}

bool MatchesWeaponReloadEmitter(const WeaponReloadPin& pin, const ZEntityRef& item, const ZEntityRef& emitter,
    const ZEntityRef& player) {
    const auto base = gameBase.load(std::memory_order_acquire);
    if (!base || !item || !emitter || !player) {
        return false;
    }
    const auto* weapon = item.QueryInterface<ZHM5ItemWeapon>();
    if (!weapon || weapon->m_pOwner != player) {
        return false;
    }
    if (pin.weaponEmitter) {
        return emitter == item || emitter == GetReloadWeaponRef(*weapon);
    }
    const auto object = reinterpret_cast<uintptr_t>(weapon);
    if (pin.signal == WeaponReloadSignal::WeaponRacked && IsVrReloadMotionSupported() &&
        Matches(object + WeaponTypeOffset, ShotgunWeaponType)) {
        return false;
    }

    // The native m_AudioSetup reference is followed by the audio entity interface at +0x5A8.
    std::array<uintptr_t, 2> audio{};
    return ReadMemory(object + WeaponAudioSetupOffset, audio) && Matches(audio[1], base + WeaponAudioVtable) &&
        (audio[0] == reinterpret_cast<uintptr_t>(emitter.m_pObj) || emitter == ReadNativeEntityRef(audio[1]));
}

bool IsVrReloadMotionSupported() {
    return motionLayoutVerified.load(std::memory_order_acquire);
}

bool IsVrReloadMotionPin(uint32_t pin) {
    return (pin == InterpolationPin || pin == MotionCompletePin) && IsVrReloadMotionSupported();
}

std::optional<VrReloadMotion> ReadVrReloadMotion(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player) {
    if (!IsVrReloadMotionPin(pin) || !emitter || !player) {
        return {};
    }
    const auto base = gameBase.load(std::memory_order_acquire);
    const bool interpolating = pin == InterpolationPin;
    if (interpolating) {
        const auto* value = data.As<float>();
        if (!value || !std::isfinite(*value) || std::abs(*value - 1.f) > FullSlideTolerance) {
            return {};
        }
    }
    const auto emitterRef = reinterpret_cast<uintptr_t>(emitter.m_pObj);
    const auto bindings = ReadOutputBindings(emitterRef);
    if (!bindings) {
        return {};
    }

    // The authored reload graph routes accepted insertions and slide gestures through these input bindings.
    std::optional<VrReloadMotion> result;
    for (size_t i = 0; i < bindings->count; ++i) {
        OutputBinding output{};
        PinHandler handler{};
        if (!ReadMemory(bindings->begin + i * sizeof(output), output) || output.pin != pin ||
            !ReadMemory(output.handler, handler) ||
            handler.invoke != base + (interpolating ? FloatPinInvoker : VoidPinInvoker)) {
            continue;
        }
        const bool inserted = !interpolating && handler.member == base + InsertHandler;
        const bool pressCheck = interpolating && handler.member == base + PressCheckProgressHandler;
        const bool racked = interpolating
            ? (handler.member == base + RackProgressHandler || pressCheck) && output.argumentType == base + ForwardedPinPayload
            : handler.member == base + RackCompleteHandler;
        if (!inserted && !racked) {
            continue;
        }
        const auto target = AddOffset(emitterRef, output.targetOffset);
        const auto controller = AddOffset(target, handler.memberOffset);
        uintptr_t owner = 0;
        NativeItemRef weapon{};
        if (!target || !Matches(controller, base + ReloadVtable) ||
            !ReadMemory(controller + ReloadOwnerOffset, owner) || owner != reinterpret_cast<uintptr_t>(player) ||
            !ReadMemory(controller + (pressCheck ? ReloadCheckWeaponOffset : ReloadWeaponOffset), weapon) ||
            !weapon.ref || !Matches(weapon.object, base + WeaponVtable)) {
            continue;
        }
        if (racked) {
            // Shotguns use the back-and-forth completion signal; their interpolation also reports the rear point.
            int32_t weaponType = 0;
            if (!ReadMemory(weapon.object + WeaponTypeOffset, weaponType) ||
                (weaponType == ShotgunWeaponType) == interpolating) {
                continue;
            }
        }
        if (pressCheck) {
            std::array<uint8_t, 2> chamber{};
            if (!ReadMemory(weapon.object + WeaponChamberOffset, chamber) || (!chamber[0] && !chamber[1])) {
                continue;
            }
        } else if (interpolating) {
            float previous = 0.f;
            if (!ReadMemory(controller + ReloadMaxSlideTravelOffset, previous) || !std::isfinite(previous) ||
                std::abs(previous - 1.f) <= FullSlideTolerance) {
                continue;
            }
        }
        const auto weaponRef = ReadNativeEntityRef(weapon.object);
        if (!weaponRef) {
            continue;
        }
        const VrReloadMotion motion{inserted ? WeaponReloadSignal::MagazineInserted : WeaponReloadSignal::WeaponRacked,
            weaponRef, pressCheck ? "PressCheckFraction" : interpolating ? "OnInterpolationTime" : "OnCompleted"};
        if (result && (result->signal != motion.signal || result->weapon != motion.weapon)) {
            return {};
        }
        result = motion;
    }
    return result;
}

bool IsVrAmmoSlotPin(uint32_t pin) {
    return pin == AmmoSlotTakePin && ammoSlotLayoutVerified.load(std::memory_order_acquire);
}

std::optional<VrAmmoSlotTake> ReadVrAmmoSlot(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player, const HeldItemSlots& held) {
    if (!IsVrAmmoSlotPin(pin) || !emitter || !player || !held.valid) {
        return {};
    }

    const auto base = gameBase.load(std::memory_order_acquire);
    const auto controller = reinterpret_cast<uintptr_t>(emitter.GetEntity());
    const auto* payload = data.As<ZEntityRef>();
    uintptr_t owner = 0;
    NativeItemRef weapon{};
    if (!payload || !*payload || !Matches(controller, base + ReloadVtable) ||
        !ReadMemory(controller + ReloadOwnerOffset, owner) || owner != reinterpret_cast<uintptr_t>(player) ||
        !ReadMemory(controller + ReloadWeaponOffset, weapon) || !Matches(weapon.object, base + WeaponVtable)) {
        return {};
    }

    const auto weaponRef = ReadNativeEntityRef(weapon.object);
    if (!weaponRef || (*payload != weaponRef && reinterpret_cast<uintptr_t>(payload->m_pObj) != weapon.ref)) {
        return {};
    }

    const auto* weaponItem = static_cast<const IItem*>(reinterpret_cast<const ZHM5ItemWeapon*>(weapon.object));
    const bool weaponInLeft = held.left == weaponItem || held.leftEntity == weaponRef;
    const bool weaponInRight = held.right == weaponItem || held.rightEntity == weaponRef;
    if (weaponInLeft == weaponInRight) {
        return {};
    }

    const auto& clipRef = weaponInLeft ? held.rightEntity : held.leftEntity;
    const auto* clipItem = weaponInLeft ? held.right : held.left;
    if (!clipRef || !clipItem) {
        return {};
    }

    // ClipGrabbed gives the selected ammo-slot item to the opposite hand, then emits ClipInsert for alignment.
    for (const auto& selection : AmmoSlotSelections) {
        NativeItemRef clip{};
        if (ReadMemory(controller + selection.itemOffset, clip) && clip.ref && clip.object &&
            (clip.ref == reinterpret_cast<uintptr_t>(clipRef.m_pObj) || clip.object == reinterpret_cast<uintptr_t>(clipItem))) {
            return VrAmmoSlotTake{weaponRef, clipRef};
        }
    }
    return {};
}

bool IsVrAmmoSlotReturnSupported() {
    return ammoSlotReturnVerified.load(std::memory_order_acquire);
}

bool IsVrAmmoSlotReturnPin(uint32_t pin) {
    return pin == AmmoSlotCancelPin && IsVrAmmoSlotReturnSupported();
}

ZEntityRef ReadVrAmmoSlotReturn(const ZEntityRef& emitter, const ZHitman5* player) {
    if (!IsVrAmmoSlotReturnSupported() || !emitter || !player) {
        return {};
    }
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto emitterRef = reinterpret_cast<uintptr_t>(emitter.m_pObj);
    const auto bindings = ReadOutputBindings(emitterRef);
    if (!bindings) {
        return {};
    }

    // The clip alignment's cancellation is wired to the local reload controller's ClipDropped input.
    for (size_t i = 0; i < bindings->count; ++i) {
        OutputBinding output{};
        PinHandler handler{};
        if (!ReadMemory(bindings->begin + i * sizeof(output), output) || output.pin != AmmoSlotCancelPin ||
            !ReadMemory(output.handler, handler) || handler.invoke != base + VoidPinInvoker ||
            handler.member != base + DropClipHandler) {
            continue;
        }
        const auto target = AddOffset(emitterRef, output.targetOffset);
        const auto controller = AddOffset(target, handler.memberOffset);
        uintptr_t owner = 0;
        NativeItemRef weapon{};
        if (target && Matches(controller, base + ReloadVtable) &&
            ReadMemory(controller + ReloadOwnerOffset, owner) && owner == reinterpret_cast<uintptr_t>(player) &&
            ReadMemory(controller + ReloadWeaponOffset, weapon) && Matches(weapon.object, base + WeaponVtable)) {
            return ReadNativeEntityRef(weapon.object);
        }
    }
    return {};
}
