#include <Windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>

#include <Glacier/ZAction.h>

#include "PropButtonBinding.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam).
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uint32_t GetTrue = 0x342170C0;
constexpr uintptr_t FloatType = 0x23798F8;
constexpr uintptr_t FloatPinInvoker = 0xA97D0;
constexpr uintptr_t AdapterSetValue = 0x3432E0;
constexpr uintptr_t AdapterVtable = 0x1DDDC78;
constexpr uintptr_t AdapterFloatVtable = 0x1DDDC48;
constexpr uintptr_t SubactionVtable = 0x1D6EBC8;
constexpr uintptr_t ManagerSlot = 0x30CCB98;
constexpr uintptr_t ManagerVtable = 0x1DDD1E0;
constexpr uintptr_t ManagerInterfaceVtable = 0x1DDD1D0;
constexpr uintptr_t Controllers = 0x315E7B0;
constexpr uint64_t InlineArray = 1ull << 62;

struct NativeArray {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct ArrayRange {
    uintptr_t begin;
    size_t count;
};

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

struct NativeActionRef {
    uintptr_t entity;
    uintptr_t object;
};

static_assert(sizeof(NativeArray) == 0x18 && sizeof(OutputBinding) == 0x28 && offsetof(OutputBinding, pin) == 0x20);
static_assert(offsetof(PinHandler, member) == 8 && offsetof(PinHandler, memberOffset) == 0x10);
static_assert(sizeof(NativeActionRef) == 0x10 && offsetof(ZEntityType, m_pOutputPins) == 0x40);

std::atomic<uintptr_t> gameBase = 0;

template<class T>
bool ReadMemory(uintptr_t address, T& result) {
    if (address < 0x10000 || address % alignof(T) != 0) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &result,
        sizeof(T), &bytesRead) && bytesRead == sizeof(T);
}

template<size_t Size>
bool MatchesBytes(uintptr_t address, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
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

template<class T>
std::optional<ArrayRange> ReadArray(uintptr_t address, size_t limit) {
    NativeArray array{};
    if (!ReadMemory(address, array)) {
        return {};
    }
    if ((array.flags & InlineArray) != 0) {
        const size_t count = array.flags & 0xFF;
        return count <= limit && count <= offsetof(NativeArray, flags) / sizeof(T)
            ? std::optional(ArrayRange{address, count}) : std::nullopt;
    }
    if (array.end < array.begin || (array.end - array.begin) % sizeof(T) != 0) {
        return {};
    }
    const size_t count = (array.end - array.begin) / sizeof(T);
    return count <= limit ? std::optional(ArrayRange{array.begin, count}) : std::nullopt;
}

bool HasVtable(uintptr_t object, uintptr_t expected) {
    uintptr_t vtable = 0;
    return ReadMemory(object, vtable) && vtable == expected;
}

ZEntityRef GetEntityRef(uintptr_t object) {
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

ZEntityRef FindControllerOwner(uintptr_t base, const NativeActionRef& action) {
    uintptr_t managerInterface = 0;
    if (!ReadMemory(base + ManagerSlot, managerInterface) || managerInterface < sizeof(uintptr_t) ||
        !HasVtable(managerInterface, base + ManagerInterfaceVtable)) {
        return {};
    }
    const auto manager = managerInterface - sizeof(uintptr_t);
    if (!HasVtable(manager, base + ManagerVtable)) {
        return {};
    }
    const auto actions = ReadArray<NativeActionRef>(manager + 0x68, 128);
    const auto controllers = ReadArray<uintptr_t>(base + Controllers, 1);
    if (!actions || !controllers || controllers->count != 1) {
        return {};
    }
    uintptr_t controller = 0;
    uintptr_t owner = 0;
    if (!ReadMemory(controllers->begin, controller) || !ReadMemory(AddOffset(controller, 0xA8), owner) || !owner) {
        return {};
    }
    for (size_t i = 0; i < actions->count; ++i) {
        NativeActionRef candidate{};
        if (!ReadMemory(actions->begin + i * sizeof(candidate), candidate)) {
            return {};
        }
        if (candidate.entity == action.entity && candidate.object == action.object) {
            return ZEntityRef(reinterpret_cast<ZEntityType**>(owner));
        }
    }
    return {};
}

std::optional<PropButtonBinding> ReadAdapter(uintptr_t base, uintptr_t object) {
    float previous = 0.0f;
    uint8_t active = 0;
    NativeActionRef action{};
    if (!HasVtable(object, base + AdapterVtable) || !HasVtable(object + 0x18, base + AdapterFloatVtable) ||
        !ReadMemory(object + 0x28, previous) || !std::isfinite(previous) || previous < 0.0f || previous >= 1.0f ||
        !ReadMemory(object + 0x68, active) || active != 1 || !ReadMemory(object + 0x30, action) ||
        !action.entity || !HasVtable(action.object, base + SubactionVtable)) {
        return {};
    }

    const auto adapter = GetEntityRef(object);
    if (!adapter) {
        return {};
    }
    uint32_t source = 0;
    std::optional<EHeroHand> hand;
    if (ReadMemory(object + 0x64, source) && (source == 1 || source == 2)) {
        hand = source == 1 ? EHeroHand::Right : EHeroHand::Left;
    }
    return PropButtonBinding{adapter, FindControllerOwner(base, action), hand, true};
}

} // namespace

bool InitializePropButtonBinding() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadMemory(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < sizeof(dos) ||
        dos.e_lfanew > 0x1000 || !ReadMemory(base + dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.TimeDateStamp != GameTimestamp ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage != GameImageSize ||
        nt.OptionalHeader.CheckSum != GameChecksum) {
        return false;
    }

    constexpr auto bindingLookup = std::to_array<uint8_t>({
        0x4C, 0x8B, 0x47, 0x40, 0x4D, 0x8B, 0x50, 0x10,
    });
    constexpr auto outputDispatch = std::to_array<uint8_t>({
        0x48, 0x8B, 0x57, 0xF8, 0x48, 0x8B, 0x4F, 0x08, 0x49, 0x03, 0xD6, 0x48, 0x3B, 0xCE, 0x74, 0x15,
    });
    constexpr auto floatInvoker = std::to_array<uint8_t>({
        0x0F, 0x10, 0x11, 0x4D, 0x8B, 0x40, 0x08, 0x66, 0x0F, 0x6F, 0xC2, 0x66, 0x0F, 0x73, 0xD8, 0x08,
    });
    constexpr auto setValue = std::to_array<uint8_t>({0xF3, 0x0F, 0x11, 0x49, 0x28, 0xC3});
    constexpr auto readFloatType = std::to_array<uint8_t>({0x48, 0x8D, 0x05, 0xF6, 0x65, 0x03, 0x02});
    constexpr auto storeAction = std::to_array<uint8_t>({
        0x48, 0x8B, 0x82, 0x38, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xF2, 0x48, 0x89, 0x41, 0x10,
        0x48, 0x8B, 0x82, 0x40, 0x01, 0x00, 0x00, 0x48, 0x89, 0x41, 0x18,
    });
    constexpr auto activate = std::to_array<uint8_t>({0xC6, 0x45, 0x50, 0x01});
    constexpr auto deactivate = std::to_array<uint8_t>({0xC6, 0x45, 0x50, 0x00});
    constexpr auto left = std::to_array<uint8_t>({0xC7, 0x41, 0x64, 0x02, 0x00, 0x00, 0x00, 0xC3});
    constexpr auto right = std::to_array<uint8_t>({0xC7, 0x41, 0x64, 0x01, 0x00, 0x00, 0x00, 0xC3});
    constexpr auto managerSlot = std::to_array<uint8_t>({0x4C, 0x89, 0x35, 0x1E, 0x2E, 0xD7, 0x02});
    constexpr auto controllerList = std::to_array<uint8_t>({0x48, 0x8D, 0x15, 0xA2, 0x31, 0xE0, 0x02});
    constexpr auto controllerOwner = std::to_array<uint8_t>({0x48, 0x8B, 0x9E, 0xA8, 0x00, 0x00, 0x00});
    constexpr auto actionList = std::to_array<uint8_t>({0x4D, 0x8D, 0x75, 0x68, 0x49, 0x8B, 0xD4, 0x49, 0x8B, 0xCE});
    if (!MatchesBytes(base + 0xF3CFB0, bindingLookup) || !MatchesBytes(base + 0xF3EB80, outputDispatch) ||
        !MatchesBytes(base + FloatPinInvoker, floatInvoker) || !MatchesBytes(base + AdapterSetValue, setValue) ||
        !MatchesBytes(base + 0x3432FB, readFloatType) || !MatchesBytes(base + 0x3438CF, storeAction) ||
        !MatchesBytes(base + 0x343668, activate) || !MatchesBytes(base + 0x343768, deactivate) ||
        !MatchesBytes(base + 0x343570, left) || !MatchesBytes(base + 0x343580, right) ||
        !MatchesBytes(base + 0x359D73, managerSlot) || !MatchesBytes(base + 0x35B607, controllerList) ||
        !MatchesBytes(base + 0x3566A5, controllerOwner) || !MatchesBytes(base + 0x35B7BC, actionList)) {
        return false;
    }
    gameBase.store(base, std::memory_order_release);
    return true;
}

std::optional<PropButtonBinding> ReadPropButtonBinding(const ZEntityRef& emitter, uint32_t pin) {
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto emitterRef = reinterpret_cast<uintptr_t>(emitter.m_pObj);
    uintptr_t type = 0;
    uintptr_t pins = 0;
    if (!base || pin != GetTrue || !ReadMemory(emitterRef, type) || type % alignof(ZEntityType) != 0 ||
        !ReadMemory(AddOffset(type, offsetof(ZEntityType, m_pOutputPins)), pins)) {
        return {};
    }
    const auto outputs = ReadArray<OutputBinding>(pins, 128);
    if (!outputs) {
        return {};
    }

    std::optional<PropButtonBinding> result;
    for (size_t i = 0; i < outputs->count; ++i) {
        OutputBinding output{};
        if (!ReadMemory(outputs->begin + i * sizeof(output), output)) {
            return {};
        }
        if (output.pin != pin || output.argumentType != base + FloatType) {
            continue;
        }
        PinHandler handler{};
        float argument = 0.0f;
        if (!ReadMemory(output.handler, handler) || handler.invoke != base + FloatPinInvoker ||
            handler.member != base + AdapterSetValue || !ReadMemory(output.argument, argument) || argument != 1.0f) {
            continue;
        }
        const auto target = AddOffset(emitterRef, output.targetOffset);
        if (!target) {
            continue;
        }
        if (const auto binding = ReadAdapter(base, AddOffset(target, handler.memberOffset))) {
            if (result && result->adapter != binding->adapter) {
                return {};
            }
            result = binding;
        }
    }
    return result;
}
