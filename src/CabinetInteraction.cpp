#include "CabinetInteraction.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include <Glacier/EntityFactory.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZSequence.h>

namespace {

constexpr uint32_t OnAlignedLeft = 0xB60AEE10;
constexpr uint32_t OnAlignedRight = 0xEAD8E113;
constexpr uint32_t OnGripAccepted = 0x2F02215A;
constexpr uint32_t OnCancelled = 0x7C1405CC;
constexpr uint32_t OnCompleted = 0xBF19A265;
constexpr uint32_t OnGripReleased = 0x6A766925;
constexpr uint32_t OnPoseInvalid = 0xF4D5F27E;
constexpr uint32_t OnInterpolationTime = 0x316FFC9A;

// HITMAN3.exe 3.290.1.0 Steam. This instruction reads the local owner and its VR state.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uintptr_t AlignVtable = 0x1E0AAE0;
constexpr uintptr_t AlignTypeId = 0x462F960;
constexpr uintptr_t AlignOwnerRead = 0x52E501;
constexpr uintptr_t AlignOwnerOffset = 0x20;
constexpr uintptr_t AlignPhaseOffset = 0x48;
constexpr uintptr_t AlignProgressOffset = 0x50;
constexpr uintptr_t AlignHandOffset = 0xDC;
constexpr uintptr_t AlignGripOffset = 0xE0;
constexpr uintptr_t AlignSequenceOffset = 0x2E8;
constexpr uintptr_t AlignManager = 0x30CE7E0;
constexpr uintptr_t AlignManagerVtable = 0x1E0AA48;
constexpr uintptr_t AlignManagerActiveOffset = 0x180;
constexpr uintptr_t AlignManagerStore = 0x533AAE;
enum class AlignPhase : uint32_t { AwaitingGrip = 1, Aligning = 2, Active = 3 };

constexpr std::array<uint8_t, 15> AlignOwnerBytes{
    0x48, 0x8B, 0x4B, 0x20, 0x48, 0x8B, 0x81, 0xC8, 0x0E, 0x00, 0x00, 0x48, 0x8B, 0x50, 0x60,
};
constexpr std::array<uint8_t, 21> AlignManagerStoreBytes{
    0x49, 0x89, 0x86, 0x80, 0x01, 0x00, 0x00, 0x44, 0x8B, 0xC6, 0x49, 0x8B, 0x47, 0x08,
    0x49, 0x89, 0x86, 0x88, 0x01, 0x00, 0x00,
};
constexpr std::array<uint8_t, 13> AcceptGripBytes{
    0xC6, 0x83, 0xE0, 0x00, 0x00, 0x00, 0x01, 0x89, 0xBB, 0xDC, 0x00, 0x00, 0x00,
};
constexpr std::array<uint8_t, 16> EmitAcceptedGripBytes{
    0x8B, 0x15, 0xFD, 0x3B, 0x81, 0x01, 0x4C, 0x8D, 0x44, 0x24, 0x20, 0xE8, 0x27, 0x05, 0xA1, 0x00,
};
constexpr std::array<uint8_t, 7> BeginAlignmentBytes{0xC7, 0x46, 0x48, 0x02, 0x00, 0x00, 0x00};

struct NativeEntityRef {
    ZEntityType** entity;
    uintptr_t interfaceAddress;
};

struct CabinetTarget {
    CabinetTargetKind kind;
    ZEntityRef target;
};

std::atomic<uintptr_t> gameBase = 0;

template <typename T>
bool ReadMemory(uintptr_t address, T& value) {
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value, sizeof(value),
        &bytesRead) && bytesRead == sizeof(value);
}

template <size_t Size>
bool MatchesBytes(uintptr_t address, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> bytes{};
    return ReadMemory(address, bytes) && bytes == expected;
}

bool HasAlignmentVtable(uintptr_t alignment, uintptr_t base) {
    uintptr_t vtable = 0;
    return alignment && ReadMemory(alignment, vtable) && vtable == base + AlignVtable;
}

uintptr_t GetAlignment(const ZEntityRef& emitter, uintptr_t base) {
    auto alignment = reinterpret_cast<uintptr_t>(emitter.GetEntity());
    if (HasAlignmentVtable(alignment, base)) {
        return alignment;
    }
    const auto* type = emitter ? emitter->GetType() : nullptr;
    if (!type || !type->m_pInterfaceData || !Globals::TypeRegistry || !*Globals::TypeRegistry) {
        return 0;
    }
    const auto* alignType = reinterpret_cast<const STypeID*>(base + AlignTypeId);
    alignment = reinterpret_cast<uintptr_t>(emitter.QueryInterface(alignType));
    return HasAlignmentVtable(alignment, base) ? alignment : 0;
}

bool IsPlayerAlignment(uintptr_t alignment, const ZHitman5* player) {
    const ZHitman5* owner = nullptr;
    return alignment && ReadMemory(alignment + AlignOwnerOffset, owner) && owner == player;
}

std::optional<AlignPhase> ReadGripPhase(uintptr_t alignment) {
    AlignPhase phase{};
    uint8_t grip = 0;
    if (!ReadMemory(alignment + AlignPhaseOffset, phase) || phase < AlignPhase::AwaitingGrip ||
        phase > AlignPhase::Active || !ReadMemory(alignment + AlignGripOffset, grip) || grip != 1) {
        return std::nullopt;
    }
    return phase;
}

std::optional<EHeroHand> ReadHand(uintptr_t alignment) {
    EHeroHand hand{};
    if (ReadMemory(alignment + AlignHandOffset, hand) && (hand == EHeroHand::Left || hand == EHeroHand::Right)) {
        return hand;
    }
    return std::nullopt;
}

std::optional<float> ReadProgress(uintptr_t alignment) {
    float progress = 0.0f;
    if (ReadMemory(alignment + AlignProgressOffset, progress) && std::isfinite(progress) &&
        progress >= 0.0f && progress <= 1.0f) {
        return progress;
    }
    return std::nullopt;
}

// Authored in the active chunk0patch4 cabinet and crate templates.
struct BlueprintChild {
    int index;
    uint64_t entityId;
    uint64_t blueprintId;
};

constexpr uint64_t ClosetBlueprint = 0x00E9FF12BE38DE4C;
constexpr uint64_t CrateBlueprint = 0x008BABD81AFEC24A;
constexpr uint64_t WinchBlueprint = 0x008973E2F1C6B30E;
constexpr uint64_t ManipulateBlueprint = 0x00D4EF5FA8821ACF;
constexpr BlueprintChild ClosetVrPackage{22, 0x059C410C3A5067E7, 0x00C03642A2A57C0F};
constexpr BlueprintChild CrateVrPackage{3, 0xFA66867141AFCD28, 0x00BB78772F58D28D};
constexpr BlueprintChild LeftDoor{3, 0xE20D2D36A9B35231, ManipulateBlueprint};
constexpr BlueprintChild RightDoor{13, 0x4C8144772400F750, ManipulateBlueprint};
constexpr BlueprintChild CrateDoor{9, 0x4C02B0AAC4D3C517, ManipulateBlueprint};
constexpr BlueprintChild WinchHandle{8, 0x6FD0EFDFD0DB05E6, ManipulateBlueprint};
constexpr BlueprintChild WinchVisual{4, 0x930C170B97FFBE44, 0x005FEEE6C3D12BF2};
constexpr BlueprintChild WinchSequence{18, 0xF657E344004A006E, 0x0020F10B27E523EA};
constexpr BlueprintChild InterpolationTrigger{1, 0xD20C28E39FAD3E62, 0x00759A5FCAF1E1E9};
constexpr BlueprintChild AlignHelper{1, 0x606F80BAD8E60C45, 0x0029347287C09403};
constexpr BlueprintChild AlignEmitter{1, 0xBBA5C08263F07BA4, 0x0080CB617CA8DCC2};

struct TemplateInstance {
    ZEntityRef entity;
    ZEntityBlueprintFactoryBase* factory;
};

std::optional<TemplateInstance> ReadChild(const TemplateInstance& parent, const BlueprintChild& child) {
    if (parent.factory->GetSubEntitiesCount() <= child.index ||
        parent.factory->GetSubEntityId(child.index) != child.entityId) {
        return std::nullopt;
    }
    auto* factory = parent.factory->GetSubEntityBlueprint(child.index);
    if (!factory || factory->m_ridResource.GetID() != child.blueprintId) {
        return std::nullopt;
    }
    const ZEntityRef entity(parent.factory->GetSubEntity(parent.entity.m_pObj, child.index));
    return entity ? std::optional(TemplateInstance{entity, factory}) : std::nullopt;
}

template <typename... Children>
bool MatchesChildPath(const TemplateInstance& parent, const ZEntityRef& emitter, const BlueprintChild& child,
    const Children&... rest) {
    const auto instance = ReadChild(parent, child);
    if (!instance) {
        return false;
    }
    if constexpr (sizeof...(rest) == 0) {
        return instance->entity == emitter;
    } else {
        return MatchesChildPath(*instance, emitter, rest...);
    }
}

bool MatchesEmitter(const TemplateInstance& root, CabinetTargetKind target, const ZEntityRef& emitter) {
    if (target == CabinetTargetKind::Winch) {
        return MatchesChildPath(root, emitter, WinchHandle, InterpolationTrigger, AlignHelper, AlignEmitter);
    }
    if (target == CabinetTargetKind::Crate) {
        return MatchesChildPath(root, emitter, CrateVrPackage, CrateDoor, InterpolationTrigger, AlignHelper, AlignEmitter);
    }
    const auto package = ReadChild(root, ClosetVrPackage);
    return package &&
        (MatchesChildPath(*package, emitter, LeftDoor, InterpolationTrigger, AlignHelper, AlignEmitter) ||
         MatchesChildPath(*package, emitter, RightDoor, InterpolationTrigger, AlignHelper, AlignEmitter));
}

std::optional<CabinetTargetKind> IdentifyBlueprint(const ZEntityBlueprintFactoryBase* factory) {
    if (!factory || !factory->IsTemplateEntityBlueprintFactory()) {
        return std::nullopt;
    }
    switch (factory->m_ridResource.GetID()) {
        case ClosetBlueprint: return CabinetTargetKind::Closet;
        case CrateBlueprint: return CabinetTargetKind::Crate;
        case WinchBlueprint: return CabinetTargetKind::Winch;
        default: return std::nullopt;
    }
}

std::optional<CabinetTarget> FindCabinet(const ZEntityRef& emitter) {
    // Some instances use a different logical parent from their factory owner.
    std::array<ZEntityRef, 16> ancestors{emitter};
    size_t count = 1;
    for (size_t index = 0; index < count; ++index) {
        const auto& entity = ancestors[index];
        auto* factory = entity.GetBlueprintFactory();
        if (const auto kind = IdentifyBlueprint(factory); kind && MatchesEmitter({entity, factory}, *kind, emitter)) {
            return CabinetTarget{*kind, entity};
        }
        for (const auto& parent : {entity.GetOwningEntity(), entity.GetLogicalParent()}) {
            const auto end = ancestors.begin() + count;
            if (count < ancestors.size() && parent && std::find(ancestors.begin(), end, parent) == end) {
                ancestors[count++] = parent;
            }
        }
    }
    return std::nullopt;
}

std::optional<CabinetTarget> ReadControlledSequence(uintptr_t alignment) {
    NativeEntityRef ref{};
    if (!ReadMemory(alignment + AlignSequenceOffset, ref) || !ref.entity || !ref.interfaceAddress) {
        return std::nullopt;
    }
    const ZEntityRef sequence(ref.entity);
    const auto* type = sequence->GetType();
    if (!type) {
        return std::nullopt;
    }

    // These are the authored animation sequences directly scrubbed by the VR interaction.
    CabinetTargetKind kind;
    switch (type->m_nEntityID) {
        case 0xEA3971A25E593E52: kind = CabinetTargetKind::Closet; break;
        case 0xEB200DE2E581B6F5: kind = CabinetTargetKind::Crate; break;
        case WinchSequence.entityId: kind = CabinetTargetKind::Winch; break;
        default:
            if (type->m_pInterfaceData && Globals::TypeRegistry && *Globals::TypeRegistry &&
                reinterpret_cast<uintptr_t>(sequence.QueryInterface<ZSequenceEntity>()) == ref.interfaceAddress) {
                return CabinetTarget{CabinetTargetKind::OtherProp, {}};
            }
            return std::nullopt;
    }
    for (const auto& parent : {sequence.GetLogicalParent(), sequence.GetOwningEntity()}) {
        if (kind != CabinetTargetKind::Winch && IdentifyBlueprint(parent.GetBlueprintFactory()) == kind) {
            return CabinetTarget{kind, parent};
        }
        if (kind == CabinetTargetKind::Winch && parent) {
            for (const auto& candidate : {parent, parent.GetLogicalParent(), parent.GetOwningEntity()}) {
                auto* factory = candidate.GetBlueprintFactory();
                if (IdentifyBlueprint(factory) == kind &&
                    MatchesChildPath({candidate, factory}, sequence, WinchVisual, WinchSequence)) {
                    return CabinetTarget{kind, candidate};
                }
            }
        }
    }
    return CabinetTarget{kind, {}};
}

std::optional<CabinetTarget> IdentifyTarget(const ZEntityRef& emitter, uintptr_t alignment) {
    const auto sequence = ReadControlledSequence(alignment);
    if (sequence && sequence->kind != CabinetTargetKind::OtherProp) {
        return sequence;
    }
    const auto exact = FindCabinet(emitter);
    return exact ? exact : sequence;
}

} // namespace

bool InitializeCabinetInteraction() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    uint32_t gripPin = 0;
    const bool verified = base && ReadMemory(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew < 0x1000 && ReadMemory(base + dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        nt.FileHeader.TimeDateStamp == GameTimestamp && nt.OptionalHeader.SizeOfImage == GameImageSize &&
        nt.OptionalHeader.CheckSum == GameChecksum && MatchesBytes(base + AlignOwnerRead, AlignOwnerBytes) &&
        MatchesBytes(base + AlignManagerStore, AlignManagerStoreBytes) &&
        MatchesBytes(base + 0x52E57C, AcceptGripBytes) && MatchesBytes(base + 0x52E5B9, EmitAcceptedGripBytes) &&
        MatchesBytes(base + 0x52BDAD, BeginAlignmentBytes) &&
        ReadMemory(base + 0x1D421BC, gripPin) && gripPin == OnGripAccepted;
    gameBase.store(verified ? base : 0, std::memory_order_relaxed);
    return verified;
}

bool IsCabinetInteractionPin(uint32_t pin) {
    switch (pin) {
        case OnAlignedLeft:
        case OnAlignedRight:
        case OnGripAccepted:
        case OnCancelled:
        case OnCompleted:
        case OnGripReleased:
        case OnPoseInvalid:
        case OnInterpolationTime:
            return true;
        default:
            return false;
    }
}

std::optional<CabinetInteraction> ReadCabinetInteraction(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player) {
    const uintptr_t base = gameBase.load(std::memory_order_relaxed);
    if (!base || !player || !IsCabinetInteractionPin(pin)) {
        return std::nullopt;
    }
    const uintptr_t alignment = GetAlignment(emitter, base);
    if (!IsPlayerAlignment(alignment, player)) {
        return std::nullopt;
    }

    CabinetInteraction result{};
    result.source = emitter;
    const bool start = pin == OnGripAccepted || pin == OnAlignedLeft || pin == OnAlignedRight;
    if (start || pin == OnInterpolationTime) {
        const auto phase = ReadGripPhase(alignment);
        // The accepted-grip pin fires before the hand begins alignment.
        if (!phase || (pin != OnGripAccepted && *phase != AlignPhase::Active)) {
            return std::nullopt;
        }
    }
    if (pin == OnInterpolationTime) {
        const float* interpolation = data.As<float>();
        if (!interpolation || !std::isfinite(*interpolation) || *interpolation < 0.0f || *interpolation > 1.0f) {
            return std::nullopt;
        }
        result.kind = CabinetInteractionKind::Interpolation;
        result.interpolation = *interpolation;
        result.hand = ReadHand(alignment);
    } else if (start) {
        result.kind = CabinetInteractionKind::HandleStarted;
        result.hand = ReadHand(alignment);
    } else if (pin == OnCompleted) {
        result.kind = CabinetInteractionKind::HandleCompleted;
        result.hand = ReadHand(alignment);
        result.interpolation = ReadProgress(alignment);
    } else {
        result.kind = CabinetInteractionKind::HandleEnded;
    }

    if (const auto cabinet = IdentifyTarget(emitter, alignment)) {
        result.targetKind = cabinet->kind;
        result.target = cabinet->target;
        return result;
    }
    return std::nullopt;
}

std::optional<CabinetInteraction> ReadActiveCabinetInteraction(const ZHitman5* player) {
    const uintptr_t base = gameBase.load(std::memory_order_relaxed);
    if (!base || !player) {
        return std::nullopt;
    }

    const uintptr_t manager = base + AlignManager;
    uintptr_t managerVtable = 0;
    NativeEntityRef active{};
    if (!ReadMemory(manager, managerVtable) || managerVtable != base + AlignManagerVtable ||
        !ReadMemory(manager + AlignManagerActiveOffset, active) || !active.entity ||
        !HasAlignmentVtable(active.interfaceAddress, base) || !IsPlayerAlignment(active.interfaceAddress, player)) {
        return std::nullopt;
    }
    const auto phase = ReadGripPhase(active.interfaceAddress);
    if (!phase || *phase == AlignPhase::AwaitingGrip) {
        return std::nullopt;
    }
    const auto hand = ReadHand(active.interfaceAddress);
    const auto progress = *phase == AlignPhase::Active ? ReadProgress(active.interfaceAddress) : std::nullopt;
    const ZEntityRef source(active.entity);
    const auto cabinet = IdentifyTarget(source, active.interfaceAddress);
    if (!hand || !cabinet) {
        return std::nullopt;
    }
    const auto kind = progress ? CabinetInteractionKind::Interpolation : CabinetInteractionKind::HandleStarted;
    return CabinetInteraction{source, kind, cabinet->kind, hand, progress, cabinet->target};
}
