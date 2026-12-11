#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/ZRepository.h>

#include "PlayerItemUse.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam).
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uintptr_t MovementVtable = 0x1E4BD18;
constexpr uintptr_t SubactionVtable = 0x1D6EBC8;
constexpr uintptr_t RepositoryKeyVtable = 0x1EEF2E0;
constexpr uintptr_t PlayerSubactionMovement = 0xB40;

struct NativeTiming {
    float duration;
    float remaining;
    uint32_t otherTimers[2];
    uint8_t flag68;
    uint8_t flag69;
    uint8_t flag6A;
    uint8_t otherFlags[4];
    uint8_t cancelFlag;
};
static_assert(sizeof(NativeTiming) == 0x18 && offsetof(NativeTiming, cancelFlag) == 0x17);

struct NativeRequirements {
    ZEntityRef keywords;
    TEntityRef<ZItemRepositoryKeyEntity> item;
};
static_assert(sizeof(NativeRequirements) == 0x18 && offsetof(NativeRequirements, item) == 0x08);
static_assert(offsetof(ZItemRepositoryKeyEntity, m_RepositoryId) == 0x18);

std::atomic<uintptr_t> gameBase = 0;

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
bool MatchesBytes(uintptr_t address, uintptr_t offset, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> bytes{};
    return ReadMemory(address, offset, bytes) && bytes == expected;
}

bool MatchesVtable(uintptr_t address, uintptr_t expected) {
    uintptr_t actual = 0;
    return ReadMemory(address, 0, actual) && actual == expected;
}

std::optional<ZRepositoryID> ReadRequiredItem(const NativeRequirements& requirements, uintptr_t base) {
    const auto item = reinterpret_cast<uintptr_t>(requirements.item.m_pInterfaceRef);
    std::array<uint64_t, 2> id{};
    if (!requirements.item.m_entityRef || !MatchesVtable(item, base + RepositoryKeyVtable) ||
        !ReadMemory(item, offsetof(ZItemRepositoryKeyEntity, m_RepositoryId), id) || (id[0] == 0 && id[1] == 0)) {
        return std::nullopt;
    }
    std::optional<ZRepositoryID> result(std::in_place);
    result->m_nHigh = id[0];
    result->m_nLow = id[1];
    return result;
}

ZEntityRef ReadSelectedItem(uintptr_t movement) {
    uintptr_t weakRef = 0;
    ZEntityRef item;
    if (!ReadMemory(movement, 0x88, weakRef) || !ReadMemory(weakRef, 0, item)) {
        return {};
    }
    uintptr_t type = 0;
    if (!ReadMemory(reinterpret_cast<uintptr_t>(item.m_pObj), 0, type) || !type) {
        return {};
    }
    return item;
}

} // namespace

bool InitializePlayerItemUse() {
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

    constexpr auto selectMovement = std::to_array<uint8_t>({
        0x48, 0x8B, 0x80, 0x40, 0x0B, 0x00, 0x00,
    });
    constexpr auto interruptibleAction = std::to_array<uint8_t>({
        0x80, 0xB9, 0x78, 0x01, 0x00, 0x00, 0x00, 0x74, 0x53, 0x8B, 0x81, 0x84, 0x01, 0x00, 0x00,
    });
    constexpr auto hudProgress = std::to_array<uint8_t>({
        0x80, 0x78, 0x68, 0x00, 0x75, 0x2F, 0xF3, 0x0F, 0x10, 0x48, 0x5C, 0x0F, 0x57, 0xC0,
        0x0F, 0x2F, 0xC8, 0x76, 0x22, 0x80, 0x78, 0x6A, 0x00, 0x74, 0x06, 0x80, 0x78, 0x69, 0x00,
        0x74, 0x16, 0xF3, 0x0F, 0x5E, 0x48, 0x58,
    });
    constexpr auto setDuration = std::to_array<uint8_t>({
        0xF3, 0x41, 0x0F, 0x10, 0x80, 0x7C, 0x01, 0x00, 0x00, 0xF3, 0x0F, 0x11, 0x43, 0x58,
    });
    constexpr auto readRequirements = std::to_array<uint8_t>({
        0x48, 0x83, 0xB9, 0x50, 0x01, 0x00, 0x00, 0x00, 0x75, 0x0D, 0x48, 0x83, 0xB9, 0x40, 0x01, 0x00, 0x00, 0x00,
    });
    constexpr auto setSelectedItem = std::to_array<uint8_t>({0x48, 0x89, 0xB3, 0x88, 0x00, 0x00, 0x00});
    constexpr auto setComplete = std::to_array<uint8_t>({0xC7, 0x83, 0xB8, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00});
    constexpr auto setCancel = std::to_array<uint8_t>({
        0xC6, 0x43, 0x6F, 0x01, 0xC7, 0x43, 0x5C, 0x00, 0x00, 0x00, 0x00,
    });
    if (!MatchesBytes(base, 0x34E529, selectMovement) || !MatchesBytes(base, 0x343220, interruptibleAction) ||
        !MatchesBytes(base, 0x34E56C, hudProgress) || !MatchesBytes(base, 0x760126, setDuration) ||
        !MatchesBytes(base, 0x1C745C, readRequirements) || !MatchesBytes(base, 0x760009, setSelectedItem) ||
        !MatchesBytes(base, 0x760717, setComplete) || !MatchesBytes(base, 0x760BFD, setCancel)) {
        return false;
    }

    gameBase.store(base, std::memory_order_release);
    return true;
}

PlayerItemUseState ReadPlayerItemUse(const ZHitman5* player) {
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto playerAddress = reinterpret_cast<uintptr_t>(player);
    uintptr_t movement = 0;
    uintptr_t owner = 0;
    uint8_t active = 0;
    if (!base || !ReadMemory(playerAddress, PlayerSubactionMovement, movement) ||
        !MatchesVtable(movement, base + MovementVtable) ||
        !ReadMemory(movement, 0x38, owner) || owner != playerAddress ||
        !ReadMemory(movement, 0xC, active) || active > 1) {
        return {};
    }

    PlayerItemUseState result;
    result.valid = true;
    if (!active) {
        return result;
    }

    uintptr_t action = 0;
    uint8_t interruptible = 0;
    uint32_t actionType = 0;
    NativeRequirements requirements;
    if (!ReadMemory(movement, 0x80, action) || !MatchesVtable(action, base + SubactionVtable) ||
        !ReadMemory(action, 0x178, interruptible) || !ReadMemory(action, 0x184, actionType) ||
        !ReadMemory(action, 0x140, requirements)) {
        return {};
    }
    if (interruptible != 1 || (actionType != 0x04000000 && actionType != 0x10000000)) {
        return result;
    }

    result.requiredItem = ReadRequiredItem(requirements, base);
    result.item = ReadSelectedItem(movement);
    if (!result.requiredItem && !requirements.keywords && !result.item) {
        return result;
    }

    NativeTiming timing{};
    uint32_t phase = 0;
    if (!ReadMemory(movement, 0x58, timing) || !ReadMemory(movement, 0xB8, phase) || phase > 6 ||
        !std::isfinite(timing.duration) || !std::isfinite(timing.remaining)) {
        return {};
    }
    if (timing.duration <= 0.f) {
        return result;
    }

    result.action = action;
    if (phase == 5 || timing.cancelFlag != 0) {
        result.phase = PlayerItemUsePhase::Cancelled;
    } else if (phase == 6) {
        result.phase = PlayerItemUsePhase::Completed;
        result.progress = 1.f;
    } else if (timing.flag68 == 0 && timing.remaining > 0.f && (timing.flag6A == 0 || timing.flag69 != 0)) {
        result.phase = PlayerItemUsePhase::Active;
        result.progress = std::clamp(1.f - timing.remaining / timing.duration, 0.f, 1.f);
    } else {
        result.phase = PlayerItemUsePhase::Settling;
    }
    return result;
}
