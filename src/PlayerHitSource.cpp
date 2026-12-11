#include <Windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/ZHitman5.h>
#include <Glacier/ZSpatialEntity.h>

#include "PlayerHitSource.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam). ZHM5Health writes this ring when it applies a directional hit.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr size_t HitSourceRingOffset = 0x288;
constexpr uint32_t HitSourceCapacity = 32;

struct HitSourceEntry {
    float x;
    float y;
    float z;
    float secondsLeft;
};

static_assert(sizeof(HitSourceEntry) == 0x10);

std::atomic<bool> hitSourceLayoutSupported = false;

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

} // namespace

bool InitializePlayerHitSource() {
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

    constexpr auto writeSource = std::to_array<uint8_t>({
        0x41, 0x0F, 0x10, 0x8F, 0xE0, 0x01, 0x00, 0x00, 0x48, 0x63, 0x86, 0x88, 0x02, 0x00, 0x00,
    });
    constexpr auto advanceRing = std::to_array<uint8_t>({
        0xFF, 0x86, 0x88, 0x02, 0x00, 0x00, 0x8B, 0x86, 0x88, 0x02, 0x00, 0x00,
        0x83, 0xF8, 0x20, 0x41, 0x0F, 0x4D, 0xC6, 0x89, 0x86, 0x88, 0x02, 0x00, 0x00,
    });
    if (!MatchesBytes(base, 0x1264B7, writeSource) || !MatchesBytes(base, 0x126504, advanceRing)) {
        return false;
    }

    hitSourceLayoutSupported.store(true, std::memory_order_release);
    return true;
}

std::optional<PlayerHitSource> ReadPlayerHitSource(const ZHitman5* player, std::optional<uint32_t> previousIndex) {
    if (!hitSourceLayoutSupported.load(std::memory_order_acquire) || !player || !player->m_pHealth) {
        return std::nullopt;
    }

    const auto health = reinterpret_cast<uintptr_t>(player->m_pHealth);
    uint32_t nextIndex = 0;
    if (!ReadMemory(health, HitSourceRingOffset, nextIndex) || nextIndex >= HitSourceCapacity) {
        return std::nullopt;
    }

    PlayerHitSource result{nextIndex, std::nullopt};
    if (!previousIndex || nextIndex == *previousIndex) {
        return result;
    }

    // The engine advances the index after writing, so the previous slot contains the newest hit.
    const auto newestIndex = (nextIndex + HitSourceCapacity - 1) % HitSourceCapacity;
    const auto entryOffset = HitSourceRingOffset + sizeof(nextIndex) + newestIndex * sizeof(HitSourceEntry);
    HitSourceEntry entry{};
    if (!ReadMemory(health, entryOffset, entry) ||
        !std::isfinite(entry.secondsLeft) || entry.secondsLeft <= 0.f || entry.secondsLeft > 2.f ||
        !std::isfinite(entry.x) || !std::isfinite(entry.y) || !std::isfinite(entry.z)) {
        return result;
    }

    ZEntityRef playerRef;
    player->GetID(playerRef);
    const auto* spatial = playerRef.QueryInterface<ZSpatialEntity>();
    if (!spatial) {
        return result;
    }

    const auto origin = spatial->GetObjectToWorldMatrix().Trans;
    const HitDirection direction{entry.x - origin.x, entry.y - origin.y, entry.z - origin.z};
    if (std::isfinite(direction.x) && std::isfinite(direction.y) && std::isfinite(direction.z)) {
        result.towardSource = direction;
    }
    return result;
}
