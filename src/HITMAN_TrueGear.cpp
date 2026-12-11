#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Glacier/ZGameLoopManager.h>
#include <Glacier/ZItem.h>
#include <Glacier/ZObject.h>
#include <Glacier/ZPlayerRegistry.h>
#include <IPluginInterface.h>
#include <Logging.h>

#include "AcceptedPropAction.h"
#include "CabinetInteraction.h"
#include "ChestInventory.h"
#include "HapticPlayback.h"
#include "HeldItems.h"
#include "InteractionHold.h"
#include "NearbyExplosion.h"
#include "PlayerHitSource.h"
#include "PlayerItemUse.h"
#include "PlayerObservation.h"
#include "PropButtonBinding.h"
#include "PropButtonExtras.h"
#include "PropButtonInteraction.h"
#include "VrDoorInteraction.h"
#include "WeaponReload.h"
#include "WeaponReloadFallback.h"

class HitmanTrueGear final : public IPluginInterface {
public:
    ~HitmanTrueGear() override;
    void Init() override;
    void OnEngineInitialized() override;

private:
    enum class PropObservation { ExecutedAction, ButtonPress };

    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, bool, OnFireProjectiles, ZHM5ItemWeapon*, bool);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnMagazineChanged, IFirearm*, int32_t);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnGameEvent, ZAchievementManagerSimple*, uint32_t, const ZDynamicObject&);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, bool, OnOutputPin, ZEntityRef, uint32_t, const ZObjectRef&);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnClearScene, ZEntitySceneContext*, bool);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnLevelState, ZLevelManager*, ZLevelManager::EGameState);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnRegisterUpdate, ZUpdateEventContainer*,
        const ZDelegate<void(const SGameUpdateEvent&)>&, int, EUpdateMode);
    DECLARE_PLUGIN_DETOUR(HitmanTrueGear, void, OnRemoveUpdate, ZUpdateEventContainer*,
        const ZDelegate<void(const SGameUpdateEvent&)>&, int, EUpdateMode);

    void WriteEvent(std::string_view name, std::string_view detail = {}, std::string_view prefix = {});
    void SamplePlayer(const SGameUpdateEvent&);
    void SampleCabinetInteraction(const ZHitman5* player);
    void SampleHeldItems(const TEntityRef<ZHitman5>& player);
    void ObserveChestStores(const HeldItemSlots& previous, const ChestInventoryState& previousChest, ULONGLONG now);
    void QueueVrChestStore(const ZEntityRef& emitter, uint32_t pin, const TEntityRef<ZHitman5>& player);
    void RecordVrChestTake(const ZEntityRef& emitter, EHeroHand hand, const TEntityRef<ZHitman5>& player);
    void RecordPresentedChestTake(const ChestInventoryState& chest, size_t side, const HeldItemSlots& previous,
        const ChestInventoryState& previousChest, ULONGLONG now);
    void RecordChestInput(const ZEntityRef& item, ULONGLONG now, std::string_view detail);
    void RecordChestOutput(const ZEntityRef& item, std::string_view hand, ULONGLONG now, bool presented);
    void RecordVrHolsterAttachment(const ZEntityRef& emitter, const TEntityRef<ZHitman5>& player);
    void RecordHolsterChange(const ObservedHolster& slot, bool stored, ULONGLONG now, std::string_view detail);
    void SampleItemUse(const TEntityRef<ZHitman5>& playerRef);
    void FlushMagazineAmmo(const ZEntityRef& player);
    void RecordAmmoSlotOutput(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
        const TEntityRef<ZHitman5>& player);
    void QueueAmmoSlotReturn(const ZEntityRef& emitter, const TEntityRef<ZHitman5>& player);
    void ConfirmAmmoSlotReturns(const HeldItemSlots& held, ULONGLONG now);
    void ClearInsertedAmmo(const ZEntityRef& player, const ZEntityRef& weapon);
    void RecordWeaponReloadPin(const WeaponReloadPin& pin, const ZEntityRef& emitter, const TEntityRef<ZHitman5>& player);
    void RecordWeaponReload(WeaponReloadSignal signal, const ZEntityRef& weapon, std::string_view holder,
        std::string_view source, std::string_view trigger);
    void ResetObservation();
    void RecordExplosion(float distance, std::string_view source);
    void RecordCabinetInteraction(const CabinetInteraction& interaction);
    void RecordPropButtonInteraction(const PropButtonInteraction& interaction);
    bool ShouldRecordPropAction(const ZEntityRef& target, PropObservation observation);
    void RecordPropAction(const AcceptedPropAction& action);
    void QueuePropAction(const ZEntityRef& emitter, AcceptedPropAction action);
    void FinishPropAction(const ZEntityRef& emitter = {}, std::optional<EHeroHand> hand = {});

    std::mutex logMutex_;
    std::ofstream log_;
    HapticPlayback haptics_;
    PlayerObservation playerObservation_;
    VrDoorObservation vrDoorObservation_;
    std::mutex heldMutex_;
    ZEntityRef observedPlayer_;
    HeldItemSlots observedItems_;
    struct VrSupportGrip {
        ZEntityRef item;
        EHeroHand hand;
        bool operator==(const VrSupportGrip&) const = default;
    };
    std::optional<VrSupportGrip> observedSupportGrip_;
    ChestInventoryState observedChestInventory_;
    ULONGLONG nextHandSample_ = 0;
    std::array<ULONGLONG, 2> chestActivityUntil_{};
    struct HandChange {
        ZEntityRef item;
        std::string_view hand;
        ULONGLONG time;
        bool acquired;
        bool canTransfer;
        bool chestActive;
    };
    struct StorageChange {
        ZEntityRef item;
        ULONGLONG time;
        bool stored;
        bool backpack = false;
    };
    std::vector<HandChange> handChanges_;
    std::vector<StorageChange> storageChanges_;
    struct TimedItem {
        ZEntityRef item;
        ULONGLONG time = 0;
    };
    struct PendingMagazineAmmo {
        ZEntityRef weapon;
        ZEntityRef player;
        ULONGLONG time;
        std::string detail;
        std::string_view prefix;
    };
    std::mutex reloadMutex_;
    std::vector<PendingMagazineAmmo> pendingMagazineAmmo_;
    std::array<TimedItem, 2> recentMagazineEjects_{};
    std::array<TimedItem, 2> recentMagazineInserts_{};
    std::array<TimedItem, 2> recentWeaponRacks_{};
    bool weaponReloadSupported_ = false;
    struct PendingChestStore {
        ZEntityRef item;
        ULONGLONG time = 0;
        ULONGLONG releasedAt = 0;
        bool nativeAccepted = false;
        bool wasPresented = false;
        bool storageWasAbsent = false;
    };
    std::array<PendingChestStore, 2> pendingChestStores_{};
    std::array<TimedItem, 2> recentChestInputs_{};
    std::array<TimedItem, 2> recentChestOutputs_{};
    struct AmmoSlotTransfer {
        ZEntityRef player;
        ZEntityRef item;
        std::string_view hand;
        ULONGLONG time = 0;
        ZEntityRef weapon;
        ZEntityRef weaponInHand;
        ULONGLONG returnUntil = 0;
    };
    std::array<AmmoSlotTransfer, 2> ammoSlotTransfers_{};
    std::array<TimedItem, 3> recentHolsterInputs_{};
    struct ItemUseObservation {
        uintptr_t action = 0;
        float progress = 0.f;
        std::string_view hand = "unknown";
        bool fromPrompt = false;
        ZEntityRef item;
        ULONGLONG completionUntil = 0;
    };
    std::mutex itemUseMutex_;
    const ZHitman5* itemUsePlayer_ = nullptr;
    ULONGLONG nextPromptHoldSample_ = 0;
    ItemUseObservation itemUse_;
    ZGameLoopManager* frameUpdateManager_ = nullptr;
    std::mutex explosionMutex_;
    NearbyExplosionTracker nearbyExplosion_;
    ULONGLONG lastExplosionTime_ = 0;
    float lastExplosionDistance_ = 0.f;
    std::string_view lastExplosionSource_;
    struct CabinetGrip {
        ZEntityRef source;
        std::optional<float> lowestTravel;
        bool reportedAction = false;
    };
    std::mutex cabinetGripMutex_;
    std::array<CabinetGrip, 2> cabinetGrips_{};
    ZEntityRef sampledCabinetSource_;
    std::mutex propActionMutex_;
    struct RecentPropAction {
        ZEntityRef target;
        ULONGLONG time = 0;
    };
    std::array<RecentPropAction, 2> lastPropActions_{};
    struct PendingButtonHand {
        ZEntityRef touch;
        ULONGLONG time = 0;
    };
    std::array<PendingButtonHand, 2> pendingButtonHands_{};
    struct PendingPropAction {
        ZEntityRef emitter;
        AcceptedPropAction action;
        DWORD threadId;
    };
    std::optional<PendingPropAction> pendingPropAction_;
};

DECLARE_ZHM_PLUGIN(HitmanTrueGear)

namespace {
// ZSubaction emits ExecutedData before the optional same-emitter VR hand signal.
constexpr uint32_t ExecutedLeftHandPin = 0xC2674AE3;
constexpr uint32_t ExecutedRightHandPin = 0x1626753C;
constexpr uint32_t KillDataPin = 0x008ADEC8;
constexpr ULONGLONG transferWindowMs = 250;
constexpr ULONGLONG chestStoreWindowMs = 750;
constexpr ULONGLONG chestStoreSettleMs = 75;
constexpr ULONGLONG reloadSignalWindowMs = 120;

const ZDynamicObject* FindField(const ZDynamicObject& object, std::string_view name) {
    const auto* fields = object.As<TArray<SDynamicObjectKeyValuePair>>();
    if (!fields) {
        return nullptr;
    }

    for (const auto& field : *fields) {
        if (std::string_view(field.sKey.c_str(), field.sKey.size()) == name) {
            return &field.value;
        }
    }
    return nullptr;
}

bool IsLocalFiberWireKill(const ZObjectRef& data) {
    const auto* kill = data.As<ZDynamicObject>();
    const auto* methodField = kill ? FindField(*kill, "KillMethodBroad") : nullptr;
    const auto* method = methodField ? methodField->As<ZString>() : nullptr;
    if (!method || std::string_view(method->c_str(), method->size()) != "fiberwire" || !Globals::PlayerRegistry) {
        return false;
    }
    const auto* idField = FindField(*kill, "PlayerId");
    const auto* id = idField ? idField->As<double>() : nullptr;
    const auto player = SDK()->GetLocalPlayer();
    return id && player && std::ranges::any_of(Globals::PlayerRegistry->m_PlayerData, [&](const auto& entry) {
        const auto playerId = static_cast<uint32_t>(entry.m_nPlayerId);
        return playerId != UINT32_MAX && static_cast<double>(playerId) == *id &&
            entry.m_Controller.m_HitmanEntity == player.m_entityRef;
    });
}

struct WeaponCategory {
    std::string_view id;
    std::string_view displayName;
};

WeaponCategory ClassifyWeapon(const ZHM5ItemWeapon& weapon, eAmmoType ammo) {
    switch (ammo) {
        case eAmmoType::eAmmoRevolver: return { "revolver", "Revolver" };
        case eAmmoType::eAmmoMG: return { "machine_gun", "MachineGun" };
        case eAmmoType::eAmmoDartTranquilizer: return { "tranquilizer", "TranquilizerDart" };
        case eAmmoType::eAmmoDartEmetic: return { "emetic_dart", "EmeticDart" };
        case eAmmoType::eAmmoDartCure: return { "cure_dart", "CureDart" };
        default: break;
    }
    if (weapon.m_eAnimationCategory == EWeaponAnimationCategory::eWAC_Revolver) {
        return { "revolver", "Revolver" };
    }
    switch (weapon.m_WeaponType) {
        case eWeaponType::WT_HANDGUN: return { "pistol", "Pistol" };
        case eWeaponType::WT_SLOWGUN: return { "slow_gun", "SlowGun" };
        case eWeaponType::WT_ASSAULTRIFLE: return { "assault_rifle", "AssaultRifle" };
        case eWeaponType::WT_SMG: return { "smg", "SubmachineGun" };
        case eWeaponType::WT_SNIPER: return { "sniper_rifle", "SniperRifle" };
        case eWeaponType::WT_RPG: return { "launcher", "Launcher" };
        case eWeaponType::WT_SHOTGUN: return { "shotgun", "Shotgun" };
        default: return { "unknown", "Weapon" };
    }
}

std::string_view ReadHand(const ZObjectRef& data) {
    const auto* hand = data.As<EHeroHand>();
    if (!hand) {
        return "unknown";
    }
    switch (*hand) {
        case EHeroHand::Left: return "left";
        case EHeroHand::Right: return "right";
    }
    return "unknown";
}

std::string_view HandName(bool left, bool right) {
    if (left) {
        return right ? "both" : "left";
    }
    return right ? "right" : "unknown";
}

std::string_view HandPrefix(std::string_view hand) {
    if (hand == "left") {
        return "LeftHand";
    }
    if (hand == "right") {
        return "RightHand";
    }
    if (hand == "both") {
        return "BothHands";
    }
    return {};
}

std::string_view HeldHand(const HeldItemSlots& slots, const ZEntityRef& item) {
    if (!item) {
        return "unknown";
    }
    return HandName(slots.leftEntity == item, slots.rightEntity == item);
}

bool ChestHandContains(const std::array<ZEntityRef, 2>& hands, const ZEntityRef& item) {
    return MatchesVrChestItem(hands[0], item) || MatchesVrChestItem(hands[1], item);
}

bool ChestStorageContains(const HeldItemSlots& items, const ZEntityRef& item) {
    return items.backpackValid && (std::ranges::contains(items.backpackItems, item) ||
        std::ranges::any_of(items.backpackItems, [&](const ZEntityRef& other) {
            return MatchesVrChestItem(item, other);
        }));
}

bool PhysicalSlotContains(const HeldItemSlots& items, const ZEntityRef& item) {
    return std::ranges::any_of(items.holsters, [&](const ObservedHolster& slot) {
        return MatchesVrChestItem(slot.item, item);
    });
}

bool IsHolsteredAt(const HeldItemSlots& items, const ObservedHolster& slot) {
    return std::ranges::any_of(items.holsters, [&slot](const ObservedHolster& candidate) {
        return candidate.position == slot.position && candidate.item == slot.item;
    });
}

std::string_view ResolveItemUseHand(const ZHitman5* player, const PlayerItemUseState& use) {
    if (use.hand) {
        return *use.hand == EHeroHand::Left ? "left" : "right";
    }
    if (!use.item && !use.requiredItem) {
        return "unknown";
    }
    const auto held = ReadHeldItems(player);
    if (use.item) {
        return HeldHand(held, use.item);
    }
    const auto matchesTool = [&use](const ZEntityRef& entity) {
        const auto* item = entity.QueryInterface<ZHM5Item>();
        const auto* config = item ? item->m_pItemConfigDescriptor : nullptr;
        return config && config->m_ItemID == *use.requiredItem;
    };
    const bool left = matchesTool(held.leftEntity);
    const bool right = matchesTool(held.rightEntity);
    return left && right && held.leftEntity != held.rightEntity ? "unknown" : HandName(left, right);
}

std::string_view WeaponSlot(const ZHM5ItemWeapon& weapon, const HeldItemSlots& held) {
    const auto* item = static_cast<const IItem*>(&weapon);
    const auto* entity = static_cast<const ZEntityImpl*>(&weapon);
    return HandName(item == held.left || entity == held.leftEntity.GetEntity(),
        item == held.right || entity == held.rightEntity.GetEntity());
}

struct WeaponLog {
    std::string_view category;
    std::string_view prefix;
    std::string detail;
};

WeaponLog DescribeWeapon(const ZHM5ItemWeapon& weapon, const HeldItemSlots& held) {
    const auto* config = weapon.m_pItemConfigDescriptor;
    const auto grip = config ? config->m_ItemConfig.m_ItemHandsUse : eItemHands::IH_NONE;
    const auto ammo = weapon.GetAmmoType();
    const auto category = ClassifyWeapon(weapon, ammo);
    const auto slot = WeaponSlot(weapon, held);
    const bool twoHanded = grip == eItemHands::IH_TWOHANDED;
    const auto hand = twoHanded ? std::string_view("both") : slot;
    const auto source = slot == "both" ? "inventory"
        : twoHanded ? "item_config" : slot != "unknown" ? "inventory" : "unknown";
    const auto gripName = twoHanded ? "two_handed" : grip == eItemHands::IH_ONEHANDED ? "one_handed" : "unknown";
    auto detail = fmt::format("weapon={} weapon_type={} animation={} ammo_type={} hand={} hand_source={} slot_hand={} grip={}",
        category.id, static_cast<int>(weapon.m_WeaponType),
        static_cast<int>(weapon.m_eAnimationCategory), static_cast<int>(ammo), hand, source, slot, gripName);
    const auto prefix = twoHanded && slot != "both" ? std::string_view("TwoHanded") : HandPrefix(hand);
    return { category.displayName, prefix, std::move(detail) };
}

enum class PinScope { PlayerOwned, PlayerNamed, Explosion };

bool ShouldEmitPin(std::atomic<ULONGLONG>& last) {
    auto previous = last.load(std::memory_order_relaxed);
    const auto now = GetTickCount64();
    return (previous == 0 || now >= previous + 45) &&
        last.compare_exchange_strong(previous, now, std::memory_order_relaxed);
}

struct PinEvent {
    std::string_view nativeName;
    std::string_view event;
    PinScope scope = PinScope::PlayerOwned;
    std::string_view hand = {};
    std::string_view action = {};
    uint32_t pin = Hash::Crc32(nativeName.data(), nativeName.size());
};

constexpr auto PinEvents = [] {
    auto events = std::to_array<PinEvent>({
        { "WeaponReload", "ReloadSignal", PinScope::PlayerOwned, "unknown" },
        { "RightHandIsReloading", "ReloadingSignal", PinScope::PlayerOwned, "right" },
        { "OnThrown", "ThrowItem", PinScope::PlayerOwned, "unknown" },
        { "DeadlyThrowImpact", "DeadlyThrowImpact", PinScope::PlayerOwned },
        { "ThrowImpact", "ThrowImpactSignal", PinScope::PlayerOwned },
        { "ItemUsed", "Interact", PinScope::PlayerOwned, "unknown", "use_item" },
        { "OnInteractionBegin", "Interact", PinScope::PlayerOwned, "unknown", "begin_interaction" },
        { "HMState_OpenDoor", "Interact", PinScope::PlayerNamed, "unknown", "open_door" },
        { "HMState_CloseDoor", "Interact", PinScope::PlayerNamed, "unknown", "close_door" },
        { "StartSubdueTakedown", "StartTakedown", PinScope::PlayerNamed, "unknown" },
        { "CC_Impact_NPC", "MeleeHitNpc", PinScope::PlayerNamed, "unknown" },
        { "CC_Impact_Hitman", "GetHitByMelee", PinScope::PlayerNamed },
        { "HitmanCCBegin", "StartMelee", PinScope::PlayerNamed, "unknown" },
        { "HitmanCCEnd", "EndMelee", PinScope::PlayerNamed, "unknown" },
        { "AgilityStart", "StartAgilityMove" },
        { "HMState_JumpLandGrab", "Grab", PinScope::PlayerNamed, "unknown", "grab_ledge" },
        { "ExplosionDistance", "NearbyExplosion", PinScope::Explosion },
    });
    std::ranges::sort(events, {}, &PinEvent::pin);
    return events;
}();

bool IsPlayerOwned(ZEntityRef entity, const ZEntityRef& player) {
    if (const auto* item = entity.QueryInterface<ZHM5Item>(); item && item->m_pOwner == player) {
        return true;
    }
    for (int depth = 0; entity && depth < 6; ++depth) {
        if (entity == player || entity.GetOwningEntity() == player) {
            return true;
        }
        entity = entity.GetLogicalParent();
    }
    return false;
}

}

void HitmanTrueGear::Init() {
    wchar_t exePath[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        Logger::Error("[HITMAN_TrueGear] Could not locate the game executable.");
        return;
    }

    const auto gameDirectory = std::filesystem::path(exePath).parent_path();
    const auto path = gameDirectory / L"HITMAN_TrueGear.log";
    log_.open(path, std::ios::out | std::ios::trunc);
    if (!log_) {
        Logger::Error("[HITMAN_TrueGear] Could not open the event log.");
        return;
    }
    haptics_.Start(gameDirectory / L"HITMAN_TrueGear");

    const bool handLayoutSupported = InitializeHeldItems();
    const bool chestLayoutSupported = InitializeChestInventory();
    const bool grappleLayoutSupported = InitializePlayerGrapple();
    const bool damageLayoutSupported = InitializePlayerHitSource();
    const bool explosionLayoutSupported = Hooks::ZUpdateEventContainer_AddDelegate &&
        Hooks::ZUpdateEventContainer_RemoveDelegate && InitializeNearbyExplosion();
    const bool itemUseLayoutSupported = InitializePlayerItemUse();
    const bool interactionHoldLayoutSupported = InitializeInteractionHold();
    const bool propActionLayoutSupported = InitializeAcceptedPropAction();
    const bool cabinetLayoutSupported = InitializeCabinetInteraction();
    const bool vrDoorLayoutSupported = InitializeVrDoorInteraction();
    const bool propButtonLayoutSupported = InitializePropButtonInteraction();
    const bool propButtonBindingSupported = InitializePropButtonBinding();
    weaponReloadSupported_ = InitializeWeaponReload();
    const bool reloadFallbackSupported = InitializeWeaponReloadFallback();
    if (Hooks::ZHM5ItemWeapon_FireProjectiles) {
        Hooks::ZHM5ItemWeapon_FireProjectiles->AddDetour(this, &HitmanTrueGear::OnFireProjectiles);
    } else {
        WriteEvent("HOOK_UNAVAILABLE", "FireProjectiles");
    }

    if (Hooks::ZAchievementManagerSimple_OnEventSent) {
        Hooks::ZAchievementManagerSimple_OnEventSent->AddDetour(this, &HitmanTrueGear::OnGameEvent);
    } else {
        WriteEvent("HOOK_UNAVAILABLE", "OnEventSent");
    }

    Hooks::SignalOutputPin->AddDetour(this, &HitmanTrueGear::OnOutputPin);
    Hooks::ZHM5ItemWeapon_SetBulletsInMagazine->AddDetour(this, &HitmanTrueGear::OnMagazineChanged);
    Hooks::ZEntitySceneContext_ClearScene->AddDetour(this, &HitmanTrueGear::OnClearScene);
    Hooks::ZLevelManager_SetGameState->AddDetour(this, &HitmanTrueGear::OnLevelState);
    if (explosionLayoutSupported) {
        Hooks::ZUpdateEventContainer_AddDelegate->AddDetour(this, &HitmanTrueGear::OnRegisterUpdate);
        Hooks::ZUpdateEventContainer_RemoveDelegate->AddDetour(this, &HitmanTrueGear::OnRemoveUpdate);
    }
    WriteEvent("PLUGIN_READY", fmt::format("probe=37 hand_layout={} chest_layout={} grapple_layout={} damage_layout={} explosion_layout={} item_use_layout={} interaction_hold_layout={} prop_action_layout={} cabinet_layout={} vr_door_layout={} prop_button_layout={} prop_button_binding_layout={} weapon_reload_layout={} weapon_reload_motion={} weapon_reload_fallback={} ammo_slot_return_layout={} ZHMModSDK " ZHMMODSDK_VER,
        handLayoutSupported ? "matched" : "unsupported",
        chestLayoutSupported ? "matched" : "unsupported",
        grappleLayoutSupported ? "matched" : "unsupported",
        damageLayoutSupported ? "matched" : "unsupported",
        explosionLayoutSupported ? "matched" : "unsupported",
        itemUseLayoutSupported ? "matched" : "unsupported",
        interactionHoldLayoutSupported ? "matched" : "unsupported",
        propActionLayoutSupported ? "matched" : "unsupported",
        cabinetLayoutSupported ? "matched" : "unsupported",
        vrDoorLayoutSupported ? "matched" : "unsupported",
        propButtonLayoutSupported ? "matched" : "unsupported",
        propButtonBindingSupported ? "matched" : "unsupported",
        weaponReloadSupported_ ? "matched" : "unsupported",
        IsVrReloadMotionSupported() ? "matched" : "unsupported",
        reloadFallbackSupported ? "matched" : "unsupported",
        IsVrAmmoSlotReturnSupported() ? "matched" : "unsupported"));
}

void HitmanTrueGear::OnEngineInitialized() {
    if (!log_ || frameUpdateManager_ || !Globals::GameLoopManager) {
        return;
    }
    const ZMemberDelegate<HitmanTrueGear, void(const SGameUpdateEvent&)> delegate(this, &HitmanTrueGear::SamplePlayer);
    frameUpdateManager_ = Globals::GameLoopManager;
    frameUpdateManager_->RegisterFrameUpdate(delegate, 1, EUpdateMode::eUpdatePlayMode);
}

HitmanTrueGear::~HitmanTrueGear() {
    if (frameUpdateManager_ && Globals::GameLoopManager == frameUpdateManager_) {
        const ZMemberDelegate<HitmanTrueGear, void(const SGameUpdateEvent&)> delegate(this, &HitmanTrueGear::SamplePlayer);
        frameUpdateManager_->UnregisterFrameUpdate(delegate, 1, EUpdateMode::eUpdatePlayMode);
    }
}

void HitmanTrueGear::SamplePlayer(const SGameUpdateEvent&) {
    FinishPropAction();
    const auto player = SDK()->GetLocalPlayer();
    FlushMagazineAmmo(player.m_entityRef);
    const auto* playerInterface = player ? player.m_pInterfaceRef : nullptr;
    nearbyExplosion_.Sample(player.m_entityRef, this, [](void* context, const NearbyExplosion& explosion) {
        static_cast<HitmanTrueGear*>(context)->RecordExplosion(explosion.distance, "mass_impulse");
    });
    SampleCabinetInteraction(playerInterface);
    playerObservation_.Sample(playerInterface, this,
        [](void* context, std::string_view name, std::string_view detail) {
            static_cast<HitmanTrueGear*>(context)->WriteEvent(name, detail);
        });
    SampleItemUse(player);
    SampleHeldItems(player);
}

void HitmanTrueGear::SampleCabinetInteraction(const ZHitman5* player) {
    const auto active = ReadActiveCabinetInteraction(player);
    const auto source = active ? active->source : ZEntityRef{};
    {
        std::lock_guard lock(cabinetGripMutex_);
        const auto previous = std::exchange(sampledCabinetSource_, source);
        if (previous && previous != source) {
            if (const auto grip = std::ranges::find(cabinetGrips_, previous, &CabinetGrip::source); grip != cabinetGrips_.end()) {
                *grip = {};
            }
        }
    }
    if (active) {
        RecordCabinetInteraction(*active);
    }
}

void HitmanTrueGear::SampleItemUse(const TEntityRef<ZHitman5>& playerRef) {
    const auto* player = playerRef ? playerRef.m_pInterfaceRef : nullptr;
    std::lock_guard lock(itemUseMutex_);
    if (std::exchange(itemUsePlayer_, player) != player) {
        itemUse_ = {};
        nextPromptHoldSample_ = 0;
    }
    const auto now = GetTickCount64();
    auto use = ReadPlayerItemUse(player);
    const bool settling = use.phase == PlayerItemUsePhase::Settling;
    const bool awaitingMotion = settling && (use.action != itemUse_.action || itemUse_.fromPrompt);
    bool fromPrompt = false;
    if (player && (!use.valid || use.phase == PlayerItemUsePhase::Idle || awaitingMotion)) {
        if (now < nextPromptHoldSample_) {
            return;
        }
        nextPromptHoldSample_ = now + 25;
        const auto promptHold = ReadInteractionHold(playerRef.m_entityRef, settling);
        if (promptHold.valid && (!settling || promptHold.phase == PlayerItemUsePhase::Active)) {
            use = promptHold;
            fromPrompt = true;
        }
    }
    if (!use.valid) {
        return;
    }
    if (use.phase == PlayerItemUsePhase::Settling && use.action == itemUse_.action) {
        return;
    }

    if (use.phase != PlayerItemUsePhase::Active) {
        if (use.phase == PlayerItemUsePhase::Cancelled || now >= itemUse_.completionUntil) {
            itemUse_ = {};
        } else {
            // ItemUsed can arrive shortly after the progress bar disappears.
            itemUse_.action = 0;
        }
        return;
    }

    const bool restarted = !fromPrompt && !itemUse_.fromPrompt && use.progress + 0.001f < itemUse_.progress;
    const bool started = use.action != itemUse_.action || restarted;
    if (started) {
        itemUse_ = {};
        itemUse_.action = use.action;
    }
    if (use.hand || itemUse_.hand == "unknown") {
        itemUse_.hand = ResolveItemUseHand(player, use);
    }
    itemUse_.fromPrompt = fromPrompt;
    itemUse_.progress = use.progress;
    if (use.item) {
        itemUse_.item = use.item;
    }
    itemUse_.completionUntil = now + 150;

    if (started) {
        WriteEvent("Interact", fmt::format("action=use_item phase=start progress={:.3f} hand={} source=interaction_hold",
            use.progress, itemUse_.hand), HandPrefix(itemUse_.hand));
    }
}

void HitmanTrueGear::SampleHeldItems(const TEntityRef<ZHitman5>& player) {
    std::lock_guard lock(heldMutex_);
    const auto now = GetTickCount64();
    if (now < nextHandSample_) {
        return;
    }
    nextHandSample_ = now + 25;

    const bool samePlayer = std::exchange(observedPlayer_, player.m_entityRef) == player.m_entityRef;
    if (!samePlayer) {
        handChanges_.clear();
        storageChanges_.clear();
        for (auto& transfer : ammoSlotTransfers_) {
            if (transfer.player != player.m_entityRef) {
                transfer = {};
            }
        }
        chestActivityUntil_ = {};
        pendingChestStores_ = {};
        recentChestInputs_ = {};
        recentChestOutputs_ = {};
        recentHolsterInputs_ = {};
        observedSupportGrip_.reset();
    }

    const auto chest = ReadChestInventory(player.m_pInterfaceRef);
    const auto previousChest = std::exchange(observedChestInventory_, chest);
    if (samePlayer && chest.valid && previousChest.valid &&
        chest.activeHand.has_value() != previousChest.activeHand.has_value()) {
        const auto hand = chest.activeHand ? *chest.activeHand : *previousChest.activeHand;
        WriteEvent(chest.activeHand ? "ChestBackpackOpen" : "ChestBackpackClose",
            hand == EHeroHand::Left ? "hand=left source=vr_chest" : "hand=right source=vr_chest");
    }
    if (chest.activeHand || chest.leftInReach) {
        chestActivityUntil_[0] = now + transferWindowMs;
    }
    if (chest.activeHand || chest.rightInReach) {
        chestActivityUntil_[1] = now + transferWindowMs;
    }

    const bool leftChestActive = now < chestActivityUntil_[0];
    const bool rightChestActive = now < chestActivityUntil_[1];
    const auto hasPresentationItem = [](const ChestInventoryState& state) {
        return state.hands && ((*state.hands)[0] || (*state.hands)[1]);
    };
    const bool sampleBackpack = leftChestActive || rightChestActive ||
        (chest.vrActive && (observedItems_.leftEntity || observedItems_.rightEntity ||
            hasPresentationItem(chest) || hasPresentationItem(previousChest))) ||
        std::ranges::any_of(pendingChestStores_, [](const PendingChestStore& pending) { return bool(pending.item); });
    const auto previous = std::exchange(observedItems_, ReadHeldItems(player.m_pInterfaceRef, true, sampleBackpack));
    const auto& held = observedItems_;
    ConfirmAmmoSlotReturns(held, now);
    if (!samePlayer) {
        return;
    }

    const bool canReadBackpackTransfer = sampleBackpack && held.backpackValid && previous.backpackValid;
    bool canObserveTransfer = false;
    const auto recordHolsterChanges = [&](const HeldItemSlots& items, const HeldItemSlots& other, bool stored) {
        for (const auto& slot : items.holsters) {
            if (!slot.attacher || !slot.position) {
                continue;
            }
            const auto previousSlot = std::ranges::find(other.holsters, slot.attacher, &ObservedHolster::attacher);
            const bool changedItem = slot.item && !IsHolsteredAt(other, slot);
            const bool checkBackpack = stored && changedItem && canReadBackpackTransfer;
            const bool wasInBackpack = checkBackpack && ChestStorageContains(previous, slot.item);
            const bool inBackpack = checkBackpack && ChestStorageContains(held, slot.item);
            if (wasInBackpack == inBackpack && (previousSlot == other.holsters.end() || previousSlot->position != slot.position)) {
                continue;
            }
            canObserveTransfer = true;
            // Main and alternate slots share one physical position.
            if (!changedItem) {
                continue;
            }
            RecordHolsterChange(slot, stored, now, wasInBackpack && !inBackpack ? "source=vr_holster from=vr_chest" : "source=vr_holster");
        }
    };
    recordHolsterChanges(previous, held, false);
    recordHolsterChanges(held, previous, true);
    ObserveChestStores(previous, previousChest, now);
    if (chest.hands) {
        if (previousChest.hands) {
            for (auto& recent : recentChestOutputs_) {
                if (recent.item && ChestHandContains(*previousChest.hands, recent.item) &&
                    !ChestHandContains(*chest.hands, recent.item)) {
                    recent = {};
                }
            }
        }
        for (size_t side = 0; side < chest.hands->size(); ++side) {
            RecordPresentedChestTake(chest, side, previous, previousChest, now);
        }
    }

    if (!held.valid || !previous.valid) {
        handChanges_.clear();
        storageChanges_.clear();
        return;
    }

    std::optional<VrSupportGrip> support;
    bool fiberWireSupport = false;
    if (held.leftEntity || held.rightEntity) {
        const bool weaponSupport = HasVrWeaponSupportGrip(player.m_pInterfaceRef);
        const bool fiberWireGrip = HasVrFiberWireGrip(player.m_pInterfaceRef);
        const auto setSupport = [&](const ZEntityRef& item, const IItem* heldItem, EHeroHand hand) {
            fiberWireSupport = fiberWireGrip && IsVrFiberWireItem(heldItem);
            if (fiberWireSupport || weaponSupport) {
                support = VrSupportGrip{item, hand};
            }
        };
        // Native support grips leave the secondary inventory hand empty.
        if (held.leftEntity && !held.rightEntity) {
            setSupport(held.leftEntity, held.left, EHeroHand::Right);
        } else if (held.rightEntity && !held.leftEntity) {
            setSupport(held.rightEntity, held.right, EHeroHand::Left);
        } else if (held.leftEntity == held.rightEntity) {
            if (observedSupportGrip_ && observedSupportGrip_->item == held.leftEntity) {
                setSupport(held.leftEntity, held.left, observedSupportGrip_->hand);
            } else if ((previous.leftEntity == held.leftEntity) != (previous.rightEntity == held.rightEntity)) {
                setSupport(held.leftEntity, held.left, previous.leftEntity == held.leftEntity ? EHeroHand::Right : EHeroHand::Left);
            }
        }
    }
    const auto previousSupport = std::exchange(observedSupportGrip_, support);
    if (support && support != previousSupport) {
        const bool left = support->hand == EHeroHand::Left;
        const auto& currentHand = left ? held.leftEntity : held.rightEntity;
        const auto& previousHand = left ? previous.leftEntity : previous.rightEntity;
        if (currentHand != support->item || previousHand == support->item) {
            const std::string_view hand = left ? "left" : "right";
            WriteEvent("Grab", fmt::format("target={} hand={} source=vr_support_grip",
                fiberWireSupport ? "fiber_wire" : "item_support", hand), HandPrefix(hand));
        }
    }

    if (canReadBackpackTransfer) {
        canObserveTransfer = true;
        if (held.backpackItems != previous.backpackItems) {
            for (const auto& item : previous.backpackItems) {
                const auto count = [&](const HeldItemSlots& items) {
                    return std::ranges::count_if(items.backpackItems, [&](const ZEntityRef& other) {
                        return MatchesVrChestItem(item, other);
                    });
                };
                if (std::ranges::count(held.backpackItems, item) < std::ranges::count(previous.backpackItems, item) &&
                    count(held) < count(previous) &&
                    !std::ranges::any_of(storageChanges_, [&](const StorageChange& change) {
                        return change.backpack && change.time == now && MatchesVrChestItem(change.item, item);
                    })) {
                    storageChanges_.push_back({item, now, false, true});
                }
            }
        }
    }

    const bool leftChanged = held.leftEntity != previous.leftEntity && !MatchesVrChestItem(held.leftEntity, previous.leftEntity);
    const bool rightChanged = held.rightEntity != previous.rightEntity && !MatchesVrChestItem(held.rightEntity, previous.rightEntity);
    const auto recordHands = [&](const HeldItemSlots& items, const HeldItemSlots& other, bool acquired) {
        const bool left = leftChanged && items.leftEntity;
        const bool right = rightChanged && items.rightEntity;
        const auto recordHand = [&](const ZEntityRef& item, std::string_view hand) {
            const bool canTransfer = !ChestHandContains({other.leftEntity, other.rightEntity}, item);
            if (acquired && !canTransfer && support && support == previousSupport && support->item == item &&
                hand == (support->hand == EHeroHand::Left ? "left" : "right")) {
                return;
            }
            if (acquired && canTransfer) {
                if (auto recent = std::ranges::find_if(recentChestInputs_, [&](const TimedItem& input) {
                        return MatchesVrChestItem(input.item, item);
                    });
                    recent != recentChestInputs_.end()) {
                    *recent = {};
                }
            }
            const bool chestActive = (leftChestActive && hand != "right") || (rightChestActive && hand != "left");
            handChanges_.push_back({item, hand, now, acquired, canTransfer, chestActive});
        };
        if (left && right && items.leftEntity == items.rightEntity) {
            recordHand(items.leftEntity, "both");
            return;
        }
        if (left) {
            recordHand(items.leftEntity, "left");
        }
        if (right) {
            recordHand(items.rightEntity, "right");
        }
    };
    recordHands(previous, held, false);
    recordHands(held, previous, true);

    // Match changes across samples so a transfer only produces one log entry.
    std::erase_if(storageChanges_, [now](const StorageChange& change) {
        return now - change.time > transferWindowMs;
    });
    std::erase_if(handChanges_, [this, now, canObserveTransfer, &held](const HandChange& change) {
        if (change.acquired && std::ranges::any_of(ammoSlotTransfers_, [&](const AmmoSlotTransfer& transfer) {
                return transfer.player == observedPlayer_ && transfer.item == change.item && transfer.hand == change.hand &&
                    now - transfer.time <= transferWindowMs;
            })) {
            return true;
        }
        constexpr auto noMatch = 2 * transferWindowMs + 2;
        const auto transferScore = [&change](const StorageChange& storage) {
            const auto gap = std::max(storage.time, change.time) - std::min(storage.time, change.time);
            if (storage.stored == change.acquired || gap > transferWindowMs ||
                (storage.backpack && !change.chestActive) || !MatchesVrChestItem(storage.item, change.item)) {
                return noMatch;
            }
            // Prefer a physical slot if an item passed through the bag during the transfer.
            return storage.backpack ? gap + transferWindowMs + 1 : gap;
        };
        const auto transfer = change.canTransfer
            ? std::ranges::min_element(storageChanges_, {}, transferScore) : storageChanges_.end();
        if (transfer != storageChanges_.end() && transferScore(*transfer) != noMatch) {
            if (transfer->backpack) {
                RecordChestOutput(change.item, change.hand, now, false);
            }
            storageChanges_.erase(transfer);
            return true;
        }
        if (change.acquired && std::ranges::any_of(recentChestOutputs_, [&](const TimedItem& recent) {
                return now - recent.time <= transferWindowMs && MatchesVrChestItem(change.item, recent.item);
            })) {
            return true;
        }
        const bool awaitingSlot = change.acquired
            ? PhysicalSlotContains(held, change.item) || (change.chestActive && ChestStorageContains(held, change.item))
            : HeldHand(held, change.item) == "unknown";
        if (canObserveTransfer && change.canTransfer && awaitingSlot && now - change.time < transferWindowMs) {
            return false;
        }
        if (change.acquired) {
            WriteEvent("Grab", fmt::format("hand={} hand_source=inventory", change.hand), HandPrefix(change.hand));
        }
        return true;
    });
}

void HitmanTrueGear::ObserveChestStores(const HeldItemSlots& previous, const ChestInventoryState& previousChest, ULONGLONG now) {
    const auto& held = observedItems_;
    const auto& chest = observedChestInventory_;
    const std::array previousItems{previous.leftEntity, previous.rightEntity};
    const auto stillHeld = [&](const ZEntityRef& item, bool wasPresented) {
        if (wasPresented && chest.hands) {
            return ChestHandContains(*chest.hands, item);
        }
        return MatchesVrChestItem(held.leftEntity, item) || MatchesVrChestItem(held.rightEntity, item) ||
            (chest.hands && ChestHandContains(*chest.hands, item));
    };
    for (size_t side = 0; side < pendingChestStores_.size(); ++side) {
        auto& pending = pendingChestStores_[side];
        const bool chestNearby = now < chestActivityUntil_[side];
        const auto presentation = previousChest.hands ? (*previousChest.hands)[side] : ZEntityRef{};
        const auto item = presentation ? presentation : previousItems[side];
        if (item && (held.valid || (presentation && chest.hands)) &&
            !stillHeld(item, bool(presentation)) && (chestNearby || chest.vrActive)) {
            const bool newBagItem = previous.backpackValid && !ChestStorageContains(previous, item);
            if ((chestNearby || newBagItem) && !MatchesVrChestItem(pending.item, item)) {
                pending = {item, now, now, false, bool(presentation), newBagItem};
            }
        }
        if (!pending.item) {
            continue;
        }
        const bool physicalSlot = PhysicalSlotContains(held, pending.item) ||
            std::ranges::any_of(recentHolsterInputs_, [&](const TimedItem& input) {
                return now - input.time <= transferWindowMs && MatchesVrChestItem(input.item, pending.item);
            });
        const auto age = now - pending.time;
        if (physicalSlot || age > chestStoreWindowMs) {
            if (!physicalSlot && pending.nativeAccepted && pending.releasedAt) {
                Logger::Debug("[HITMAN_TrueGear] Chest store expired for {} hand (bag readable={}, contains item={})",
                    side == 0 ? "left" : "right", held.backpackValid, ChestStorageContains(held, pending.item));
            }
            pending = {};
        } else if ((!held.valid && !(pending.wasPresented && chest.hands)) || stillHeld(pending.item, pending.wasPresented)) {
            pending.releasedAt = 0;
        } else {
            if (!pending.releasedAt) {
                pending.releasedAt = now;
            }
            const bool logicalHandCleared = held.valid && !ChestHandContains({held.leftEntity, held.rightEntity}, pending.item);
            const bool accepted = logicalHandCleared || pending.nativeAccepted || pending.storageWasAbsent;
            if (accepted && now - pending.releasedAt >= chestStoreSettleMs && ChestStorageContains(held, pending.item)) {
                RecordChestInput(pending.item, now, pending.nativeAccepted ? "source=vr_chest_store" : "source=vr_chest");
                pending = {};
            }
        }
    }
}

void HitmanTrueGear::QueueVrChestStore(const ZEntityRef& emitter, uint32_t pin,
    const TEntityRef<ZHitman5>& player) {
    const bool itemPin = IsVrChestStoreItemPin(pin);
    const bool rumblePin = IsVrChestStorePin(pin) && !itemPin;
    const auto requested = rumblePin ? ReadVrChestRumbleRequests(emitter, player.m_pInterfaceRef) : std::array<bool, 2>{};
    if (rumblePin && !requested[0] && !requested[1]) {
        return;
    }
    const auto chest = ReadChestInventory(player.m_pInterfaceRef);
    std::lock_guard lock(heldMutex_);
    if (observedPlayer_ != player.m_entityRef || !emitter) {
        return;
    }

    const auto now = GetTickCount64();
    const std::array items{observedItems_.leftEntity, observedItems_.rightEntity};
    for (size_t side = 0; side < items.size(); ++side) {
        auto& pending = pendingChestStores_[side];
        const auto& before = observedChestInventory_.hands;
        const auto presentation = before ? (*before)[side] : ZEntityRef{};
        const bool nearby = now < chestActivityUntil_[side] || chest.activeHand ||
            (side == 0 ? chest.leftInReach : chest.rightInReach);
        auto item = presentation ? presentation : items[side];
        if (rumblePin) {
            if (!requested[side] || !item) {
                continue;
            }
        } else {
            if (!chest.vrActive && !observedChestInventory_.vrActive && !nearby) {
                continue;
            }
            if (MatchesVrChestItem(emitter, pending.item)) {
                item = pending.item;
            } else if (MatchesVrChestItem(emitter, items[side])) {
                item = items[side];
            } else if (!MatchesVrChestItem(emitter, presentation)) {
                continue;
            }
        }
        const bool accepted = rumblePin || itemPin || nearby;
        const bool newBagItem = observedItems_.backpackValid && !ChestStorageContains(observedItems_, item);
        const bool sameItem = MatchesVrChestItem(pending.item, item);
        if (!accepted && !newBagItem && !sameItem) {
            continue;
        }
        const bool wasPresented = MatchesVrChestItem(presentation, item);
        if (!sameItem || now - pending.time > chestStoreWindowMs) {
            pending = {item, now, 0, accepted, wasPresented, newBagItem};
        } else {
            pending.nativeAccepted |= accepted;
            pending.wasPresented |= wasPresented;
            pending.storageWasAbsent |= newBagItem;
        }
    }
}

void HitmanTrueGear::RecordVrChestTake(const ZEntityRef& emitter, EHeroHand hand, const TEntityRef<ZHitman5>& player) {
    const auto chest = ReadChestInventory(player.m_pInterfaceRef);
    const auto side = static_cast<size_t>(hand);
    if (!chest.hands || !MatchesVrChestItem(emitter, (*chest.hands)[side])) {
        return;
    }
    std::lock_guard lock(heldMutex_);
    if (observedPlayer_ == player.m_entityRef) {
        RecordPresentedChestTake(chest, side, observedItems_, observedChestInventory_, GetTickCount64());
    }
}

void HitmanTrueGear::RecordPresentedChestTake(const ChestInventoryState& chest, size_t side,
    const HeldItemSlots& previous, const ChestInventoryState& previousChest, ULONGLONG now) {
    const auto& item = (*chest.hands)[side];
    const bool nearby = now < chestActivityUntil_[side] || chest.activeHand ||
        (side == 0 ? chest.leftInReach : chest.rightInReach);
    if (!item || !nearby) {
        return;
    }
    const auto oldHands = previousChest.hands.value_or(std::array{previous.leftEntity, previous.rightEntity});
    if (ChestHandContains(oldHands, item) || PhysicalSlotContains(previous, item)) {
        return;
    }

    const auto recentSource = [&](bool backpack) {
        return std::ranges::any_of(storageChanges_, [&](const StorageChange& change) {
            return !change.stored && change.backpack == backpack && now - change.time <= transferWindowMs &&
                MatchesVrChestItem(item, change.item);
        });
    };
    if ((ChestStorageContains(previous, item) || recentSource(true)) && !recentSource(false)) {
        RecordChestOutput(item, side == 0 ? "left" : "right", now, true);
    }
}

void HitmanTrueGear::RecordChestInput(const ZEntityRef& item, ULONGLONG now, std::string_view detail) {
    const auto duplicate = std::ranges::find_if(recentChestInputs_, [&](const TimedItem& input) {
        return MatchesVrChestItem(input.item, item);
    });
    if (duplicate != recentChestInputs_.end() && now - duplicate->time <= transferWindowMs) {
        return;
    }
    auto replace = duplicate != recentChestInputs_.end() ? duplicate
        : std::ranges::min_element(recentChestInputs_, {}, &TimedItem::time);
    *replace = {item, now};
    for (auto& output : recentChestOutputs_) {
        if (MatchesVrChestItem(output.item, item)) {
            output = {};
        }
    }
    WriteEvent("ChestSlotInputItem", detail);
}

void HitmanTrueGear::RecordChestOutput(const ZEntityRef& item, std::string_view hand, ULONGLONG now, bool presented) {
    const auto duplicate = std::ranges::find_if(recentChestOutputs_, [&](const TimedItem& output) {
        return MatchesVrChestItem(output.item, item);
    });
    if (duplicate != recentChestOutputs_.end() && now - duplicate->time <= transferWindowMs) {
        return;
    }
    auto replace = duplicate != recentChestOutputs_.end() ? duplicate
        : std::ranges::min_element(recentChestOutputs_, {}, &TimedItem::time);
    *replace = {item, now};
    WriteEvent("ChestSlotOutputItem", presented ? "source=vr_chest_hand" : "source=vr_chest");
    WriteEvent("Grab", fmt::format("hand={} hand_source={} source=vr_chest", hand,
        presented ? "vr_hand" : "inventory"), HandPrefix(hand));
}

void HitmanTrueGear::RecordVrHolsterAttachment(const ZEntityRef& emitter, const TEntityRef<ZHitman5>& player) {
    const auto attachment = ReadVrHolsterAttachment(emitter, player.m_pInterfaceRef);
    std::lock_guard lock(heldMutex_);
    if (observedPlayer_ != player.m_entityRef) {
        return;
    }

    const auto now = GetTickCount64();
    const bool chestActive = now < chestActivityUntil_[0] || now < chestActivityUntil_[1];
    const auto isNewItem = [&](const ObservedHolster& slot) {
        return slot.position && slot.item && !IsHolsteredAt(observedItems_, slot);
    };
    const bool uniqueDestination = attachment.transferDestination && std::ranges::count_if(attachment.slots, isNewItem) == 1;
    for (const auto& slot : attachment.slots) {
        if (!isNewItem(slot)) {
            continue;
        }
        const bool fromHand = HeldHand(observedItems_, slot.item) != "unknown" ||
            std::ranges::any_of(handChanges_, [&](const HandChange& change) {
                return !change.acquired && change.item == slot.item && now - change.time <= transferWindowMs;
            });
        // One-handed holstered items can still live in the logical bag.
        const bool fromBackpack = uniqueDestination && chestActive && observedItems_.backpackValid &&
            std::ranges::contains(observedItems_.backpackItems, slot.item);
        const bool knownSlot = uniqueDestination && std::ranges::any_of(observedItems_.holsters, [&](const ObservedHolster& before) {
            return before.attacher == slot.attacher && before.position == slot.position;
        });
        if (fromHand || fromBackpack || knownSlot) {
            RecordHolsterChange(slot, true, now,
                fromBackpack ? "source=vr_holster_attach from=vr_chest" : "source=vr_holster_attach");
        }
    }
}

void HitmanTrueGear::RecordHolsterChange(const ObservedHolster& slot, bool stored, ULONGLONG now, std::string_view detail) {
    struct SlotEvents {
        std::string_view input;
        std::string_view output;
    };
    constexpr auto slotEvents = std::to_array<SlotEvents>({
        {"LeftSlotInputItem", "LeftSlotOutputItem"},
        {"RightSlotInputItem", "RightSlotOutputItem"},
        {"BackSlotInputItem", "BackSlotOutputItem"},
    });
    const auto position = static_cast<size_t>(*slot.position);
    auto& recent = recentHolsterInputs_[position];
    if (stored) {
        // The attach pin and the following inventory sample can report the same item.
        if (recent.item == slot.item && now - recent.time <= transferWindowMs) {
            return;
        }
        recent = {slot.item, now};
    } else if (recent.item == slot.item) {
        recent = {};
    }
    const auto& events = slotEvents[position];
    WriteEvent(stored ? events.input : events.output, detail);
    storageChanges_.push_back({slot.item, now, stored});
}

void HitmanTrueGear::ResetObservation() {
    haptics_.Clear();
    playerObservation_.Reset();
    vrDoorObservation_.Reset();
    nearbyExplosion_.Reset();
    {
        std::lock_guard lock(reloadMutex_);
        pendingMagazineAmmo_.clear();
        recentMagazineEjects_ = {};
        recentMagazineInserts_ = {};
        recentWeaponRacks_ = {};
    }
    {
        std::lock_guard lock(explosionMutex_);
        lastExplosionTime_ = 0;
        lastExplosionSource_ = {};
    }
    {
        std::lock_guard lock(heldMutex_);
        observedPlayer_ = {};
        observedItems_ = {};
        observedChestInventory_ = {};
        nextHandSample_ = 0;
        chestActivityUntil_ = {};
        pendingChestStores_ = {};
        recentChestInputs_ = {};
        recentChestOutputs_ = {};
        ammoSlotTransfers_ = {};
        recentHolsterInputs_ = {};
        observedSupportGrip_.reset();
        handChanges_.clear();
        storageChanges_.clear();
    }
    {
        std::lock_guard lock(itemUseMutex_);
        itemUsePlayer_ = nullptr;
        nextPromptHoldSample_ = 0;
        itemUse_ = {};
    }
    {
        std::lock_guard lock(cabinetGripMutex_);
        cabinetGrips_ = {};
        sampledCabinetSource_ = {};
    }
    {
        std::lock_guard lock(propActionMutex_);
        lastPropActions_ = {};
        pendingButtonHands_ = {};
        pendingPropAction_.reset();
    }
}

void HitmanTrueGear::WriteEvent(std::string_view name, std::string_view detail, std::string_view prefix) {
    constexpr std::string_view bothHands = "BothHands";
    if (prefix.empty() && name.starts_with(bothHands)) {
        name.remove_prefix(bothHands.size());
        prefix = bothHands;
    }
    std::string_view secondPrefix;
    const bool unknownHand = prefix.empty() && (name == "Grab" || name == "Interact" || name == "ThrowItem");
    if (unknownHand || prefix == bothHands || prefix == "TwoHanded") {
        prefix = "LeftHand";
        secondPrefix = "RightHand";
    }

    SYSTEMTIME now;
    GetLocalTime(&now);

    std::lock_guard lock(logMutex_);
    const auto writeRow = [&](std::string_view side) {
        log_ << std::setfill('0')
             << std::setw(4) << now.wYear << '-' << std::setw(2) << now.wMonth << '-' << std::setw(2) << now.wDay << ' '
             << std::setw(2) << now.wHour << ':' << std::setw(2) << now.wMinute << ':' << std::setw(2) << now.wSecond << '.'
             << std::setw(3) << now.wMilliseconds << " [" << side << name << ']';
        if (!detail.empty()) {
            log_ << ' ' << detail;
        }
        log_ << '\n';
    };
    writeRow(prefix);
    if (!secondPrefix.empty()) {
        writeRow(secondPrefix);
    }
    log_ << std::flush;
    haptics_.Post(name, detail, prefix, secondPrefix);
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, bool, OnFireProjectiles, ZHM5ItemWeapon* weapon, bool) {
    const auto player = SDK()->GetLocalPlayer();
    if (weapon && player && weapon->m_pOwner == player.m_entityRef) {
        const auto shot = DescribeWeapon(*weapon, ReadHeldItems(player.m_pInterfaceRef));
        WriteEvent(fmt::format("Fire{}", shot.category), shot.detail, shot.prefix.empty() ? "BothHands" : shot.prefix);
    }
    return { HookAction::Continue() };
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, void, OnMagazineChanged, IFirearm* firearm, int32_t newCount) {
    if (!firearm || newCount < 0) {
        return { HookAction::Continue() };
    }

    const auto player = SDK()->GetLocalPlayer();
    const auto* weapon = static_cast<const ZHM5ItemWeapon*>(firearm);
    if (!player || weapon->m_pOwner != player.m_entityRef) {
        return { HookAction::Continue() };
    }

    const auto oldCount = firearm->GetBulletsInMagazine();
    if (const auto action = ReadNativeMagazineChange(oldCount, newCount)) {
        const auto holder = WeaponSlot(*weapon, ReadHeldItems(player.m_pInterfaceRef));
        const auto weaponRef = GetReloadWeaponRef(*weapon);
        if (weaponRef && holder != "unknown") {
            RecordWeaponReload(*action, weaponRef, holder, "ammo_call", "SetBulletsInMagazine");
            return { HookAction::Continue() };
        }
    }
    if (newCount > oldCount) {
        const auto held = ReadHeldItems(player.m_pInterfaceRef);
        if (WeaponSlot(*weapon, held) != "unknown") {
            const auto magazine = DescribeWeapon(*weapon, held);
            auto detail = fmt::format("before={} after={} {}", oldCount, newCount, magazine.detail);
            const auto weaponRef = GetReloadWeaponRef(*weapon);
            if (!weaponReloadSupported_ || !weaponRef) {
                WriteEvent("MagazineAmmoAdded", detail, magazine.prefix);
                return { HookAction::Continue() };
            }

            const auto now = GetTickCount64();
            std::lock_guard lock(reloadMutex_);
            const auto recent = std::ranges::find(recentMagazineInserts_, weaponRef, &TimedItem::item);
            if (recent == recentMagazineInserts_.end() || now - recent->time >= reloadSignalWindowMs) {
                auto pending = std::ranges::find(pendingMagazineAmmo_, weaponRef, &PendingMagazineAmmo::weapon);
                PendingMagazineAmmo update{weaponRef, player.m_entityRef, now, std::move(detail), magazine.prefix};
                if (pending == pendingMagazineAmmo_.end()) {
                    pendingMagazineAmmo_.push_back(std::move(update));
                } else {
                    *pending = std::move(update);
                }
            }
        }
    }
    return { HookAction::Continue() };
}

void HitmanTrueGear::FlushMagazineAmmo(const ZEntityRef& player) {
    const auto now = GetTickCount64();
    std::lock_guard lock(reloadMutex_);
    std::erase_if(pendingMagazineAmmo_, [&](const PendingMagazineAmmo& pending) {
        if (!player || pending.player != player) {
            return true;
        }
        if (now < pending.time || now - pending.time < reloadSignalWindowMs) {
            return false;
        }
        WriteEvent("MagazineAmmoAdded", pending.detail, pending.prefix);
        return true;
    });
}

void HitmanTrueGear::RecordAmmoSlotOutput(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const TEntityRef<ZHitman5>& player) {
    const auto held = ReadHeldItems(player.m_pInterfaceRef);
    const auto take = ReadVrAmmoSlot(emitter, pin, data, player.m_pInterfaceRef, held);
    if (!take) {
        return;
    }
    const auto hand = HeldHand(held, take->item);
    if (hand != "left" && hand != "right") {
        return;
    }

    const auto now = GetTickCount64();
    std::lock_guard lock(heldMutex_);
    const bool left = hand == "left";
    auto& transfer = ammoSlotTransfers_[left ? 0 : 1];
    if (transfer.player == player.m_entityRef && transfer.item == take->item && transfer.weapon == take->weapon &&
        !transfer.returnUntil && now - transfer.time < reloadSignalWindowMs) {
        return;
    }
    transfer = {player.m_entityRef, take->item, hand, now, take->weapon, left ? held.rightEntity : held.leftEntity};
    WriteEvent("AmmoSlotOutputItem", fmt::format("hand={} source=vr_ammo_pouch trigger=ClipInsert", hand));
    WriteEvent("Grab", fmt::format("target=ammo hand={} hand_source=vr_hand source=vr_ammo_pouch", hand), HandPrefix(hand));
}

void HitmanTrueGear::QueueAmmoSlotReturn(const ZEntityRef& emitter, const TEntityRef<ZHitman5>& player) {
    const auto weapon = ReadVrAmmoSlotReturn(emitter, player.m_pInterfaceRef);
    if (!weapon) {
        return;
    }

    std::lock_guard lock(heldMutex_);
    for (auto& transfer : ammoSlotTransfers_) {
        if (transfer.player == player.m_entityRef && transfer.weapon == weapon && !transfer.returnUntil) {
            transfer.returnUntil = GetTickCount64() + transferWindowMs;
        }
    }
}

void HitmanTrueGear::ConfirmAmmoSlotReturns(const HeldItemSlots& held, ULONGLONG now) {
    if (!held.valid) {
        return;
    }

    for (auto& transfer : ammoSlotTransfers_) {
        if (!transfer.weapon) {
            continue;
        }
        const bool left = transfer.hand == "left";
        const auto& weaponInHand = left ? held.rightEntity : held.leftEntity;
        const auto& ammoHand = left ? held.leftEntity : held.rightEntity;
        if (weaponInHand != transfer.weaponInHand || (ammoHand && ammoHand != transfer.item)) {
            transfer.weapon = {};
        } else if (transfer.returnUntil && now > transfer.returnUntil) {
            transfer.weapon = {};
        } else if (transfer.returnUntil && !ammoHand) {
            transfer.weapon = {};
            WriteEvent("AmmoSlotInputItem", fmt::format("hand={} source=vr_ammo_pouch trigger=ClipDropped", transfer.hand));
        }
    }
}

void HitmanTrueGear::ClearInsertedAmmo(const ZEntityRef& player, const ZEntityRef& weapon) {
    std::lock_guard lock(heldMutex_);
    for (auto& transfer : ammoSlotTransfers_) {
        if (transfer.player == player && transfer.weapon == weapon) {
            transfer.weapon = {};
        }
    }
}

void HitmanTrueGear::RecordWeaponReloadPin(const WeaponReloadPin& pin, const ZEntityRef& emitter,
    const TEntityRef<ZHitman5>& player) {
    const auto held = ReadHeldItems(player.m_pInterfaceRef);
    const auto match = [&](const ZEntityRef& item) {
        return MatchesWeaponReloadEmitter(pin, item, emitter, player.m_entityRef);
    };
    const bool heldLeft = match(held.leftEntity);
    const bool heldRight = held.leftEntity == held.rightEntity ? heldLeft : match(held.rightEntity);
    if ((!heldLeft && !heldRight) || (heldLeft && heldRight && held.leftEntity != held.rightEntity)) {
        return;
    }
    const auto& weapon = heldLeft ? held.leftEntity : held.rightEntity;
    if (const auto* object = weapon.QueryInterface<ZHM5ItemWeapon>()) {
        const auto weaponRef = GetReloadWeaponRef(*object);
        if (weaponRef) {
            if (pin.signal == WeaponReloadSignal::MagazineInserted) {
                ClearInsertedAmmo(player.m_entityRef, weaponRef);
            }
            RecordWeaponReload(pin.signal, weaponRef, HandName(heldLeft, heldRight), "pin", pin.name);
        }
    }
}

void HitmanTrueGear::RecordWeaponReload(WeaponReloadSignal signal, const ZEntityRef& weapon, std::string_view holder,
    std::string_view source, std::string_view trigger) {
    const bool ejected = signal == WeaponReloadSignal::MagazineEjected;
    const bool inserted = signal == WeaponReloadSignal::MagazineInserted;
    // The holder presses eject. The reload controller assigns insertion and racking to the other hand.
    const std::string_view hand = holder != "left" && holder != "right" ? "unknown"
        : (holder == "left") == ejected ? "left" : "right";
    const auto prefix = hand == "unknown" ? std::string_view("BothHands") : HandPrefix(hand);
    const auto now = GetTickCount64();
    std::lock_guard lock(reloadMutex_);
    auto& recent = ejected ? recentMagazineEjects_ : inserted ? recentMagazineInserts_ : recentWeaponRacks_;
    auto last = std::ranges::find(recent, weapon, &TimedItem::item);
    if (last != recent.end() && now - last->time < reloadSignalWindowMs) {
        return;
    }
    if (last == recent.end()) {
        last = std::ranges::min_element(recent, {}, &TimedItem::time);
    }
    *last = {weapon, now};
    if (inserted) {
        // Prefer the confirmed insert over the matching magazine-count feedback.
        std::erase_if(pendingMagazineAmmo_, [&](const PendingMagazineAmmo& pending) { return pending.weapon == weapon; });
    }
    WriteEvent(ejected ? "MagazineEjected" : inserted ? "MagazineInserted" : "WeaponRacked",
        fmt::format("hand={} hand_source={} source={} trigger={}", hand,
            hand == "unknown" ? "unknown" : ejected ? "weapon_hand" : "opposite_weapon_hand", source, trigger), prefix);
}

DEFINE_PLUGIN_DETOUR(
    HitmanTrueGear, void, OnGameEvent, ZAchievementManagerSimple*, uint32_t, const ZDynamicObject& event
) {
    const auto* nameField = FindField(event, "Name");
    const auto* name = nameField ? nameField->As<ZString>() : nullptr;
    if (!name) {
        return { HookAction::Continue() };
    }

    const std::string_view eventName(name->c_str(), name->size());
    if (eventName == "ContractStart") {
        WriteEvent("StartContract");
    }

    return { HookAction::Continue() };
}

DEFINE_PLUGIN_DETOUR(
    HitmanTrueGear, bool, OnOutputPin, ZEntityRef entity, uint32_t pinId, const ZObjectRef& data
) {
    if (IsVrAmmoSlotPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            RecordAmmoSlotOutput(entity, pinId, data, player);
        }
        return { HookAction::Continue() };
    }
    if (IsVrAmmoSlotReturnPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            QueueAmmoSlotReturn(entity, player);
        }
    }
    if (IsWeaponStartReloadPin(pinId)) {
        if (IsNativeMagazineEject()) {
            const auto player = SDK()->GetLocalPlayer();
            const auto* weapon = player && entity ? entity.QueryInterface<ZHM5ItemWeapon>() : nullptr;
            if (weapon && weapon->m_pOwner == player.m_entityRef) {
                const auto holder = WeaponSlot(*weapon, ReadHeldItems(player.m_pInterfaceRef));
                if (holder != "unknown") {
                    const auto weaponRef = GetReloadWeaponRef(*weapon);
                    if (weaponRef) {
                        RecordWeaponReload(WeaponReloadSignal::MagazineEjected, weaponRef, holder, "animation_call",
                            "WeaponStartReload");
                    }
                }
            }
        }
        return { HookAction::Continue() };
    }
    if (const auto reload = ReadWeaponReloadSignal(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            RecordWeaponReloadPin(*reload, entity, player);
        }
        return { HookAction::Continue() };
    }
    if (IsVrReloadMotionPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            if (const auto motion = ReadVrReloadMotion(entity, pinId, data, player.m_pInterfaceRef)) {
                const auto* weapon = motion->weapon.QueryInterface<ZHM5ItemWeapon>();
                if (weapon && weapon->m_pOwner == player.m_entityRef) {
                    const auto weaponRef = GetReloadWeaponRef(*weapon);
                    const auto holder = WeaponSlot(*weapon, ReadHeldItems(player.m_pInterfaceRef));
                    if (weaponRef && holder != "unknown") {
                        if (motion->signal == WeaponReloadSignal::MagazineInserted) {
                            ClearInsertedAmmo(player.m_entityRef, weaponRef);
                        }
                        RecordWeaponReload(motion->signal, weaponRef, holder, "vr_motion", motion->pinName);
                    }
                }
            }
        }
    }
    if (IsVrDoorInteractionPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            if (const auto door = vrDoorObservation_.Observe(entity, pinId, data, player.m_entityRef)) {
                const std::string_view side = door->hand == EHeroHand::Left ? "left" : "right";
                const auto action = door->action == VrDoorAction::Open ? "open_door" : "close_door";
                WriteEvent("Interact", fmt::format("action={} target=door hand={} hand_source=payload source=vr_door_touch",
                    action, side), HandPrefix(side));
            }
        }
        return { HookAction::Continue() };
    }
    if (pinId == KillDataPin) {
        static std::atomic<ULONGLONG> lastFiberWireKill{};
        if (IsLocalFiberWireKill(data) && ShouldEmitPin(lastFiberWireKill)) {
            WriteEvent("FiberWireImpact", "hand=both source=kill_data", "BothHands");
        }
        return { HookAction::Continue() };
    }
    if (IsVrHolsterAttachPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            RecordVrHolsterAttachment(entity, player);
        }
    }
    const auto chestHandState = ReadVrChestHandState(pinId, data);
    if (IsVrChestStorePin(pinId) || chestHandState == 0) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            QueueVrChestStore(entity, pinId, player);
        }
    } else if (chestHandState) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            const auto hand = *chestHandState <= 2 ? EHeroHand::Left : EHeroHand::Right;
            RecordVrChestTake(entity, hand, player);
        }
    }
    if (IsPropButtonInteractionPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            if (const auto button = ReadPropButtonInteraction(entity, pinId, player.m_entityRef)) {
                RecordPropButtonInteraction(*button);
                return { HookAction::Continue() };
            }
        }
    }
    if (IsPropButtonExtraPin(pinId)) {
        if (const auto key = ReadPropButtonExtra(entity, pinId); key && SDK()->GetLocalPlayer() &&
            ShouldRecordPropAction(key->target, PropObservation::ButtonPress)) {
            const std::string_view hand = key->hand == EHeroHand::Left ? "left" : "right";
            WriteEvent("Interact", fmt::format("action=press_button target=world_keypad hand={} source=vr_touch", hand),
                HandPrefix(hand));
            return { HookAction::Continue() };
        }
    }
    if (IsCabinetInteractionPin(pinId)) {
        if (const auto player = SDK()->GetLocalPlayer()) {
            if (const auto interaction = ReadCabinetInteraction(entity, pinId, data, player.m_pInterfaceRef)) {
                RecordCabinetInteraction(*interaction);
            }
        }
        return { HookAction::Continue() };
    }
    if (pinId == ExecutedLeftHandPin || pinId == ExecutedRightHandPin) {
        if (entity) {
            FinishPropAction(entity, pinId == ExecutedLeftHandPin ? EHeroHand::Left : EHeroHand::Right);
        }
        return { HookAction::Continue() };
    }
    if (IsAcceptedPropActionPin(pinId)) {
        if (entity) {
            // A later execution on the same action must not supply the previous actor's hand.
            FinishPropAction(entity);
        }
        if (const auto player = SDK()->GetLocalPlayer()) {
            if (auto action = ReadAcceptedPropAction(entity, pinId, data, player.m_entityRef)) {
                if (action->kind != PropActionKind::Generic) {
                    QueuePropAction(entity, std::move(*action));
                } else {
                    RecordPropAction(*action);
                }
            }
        }
        return { HookAction::Continue() };
    }

    const auto entry = std::ranges::lower_bound(PinEvents, pinId, {}, &PinEvent::pin);
    if (entry == PinEvents.end() || entry->pin != pinId) {
        return { HookAction::Continue() };
    }

    const auto player = SDK()->GetLocalPlayer();
    if (!player) {
        return { HookAction::Continue() };
    }

    if (entry->scope == PinScope::Explosion) {
        if (const auto* distance = data.As<float>()) {
            RecordExplosion(*distance, "pin");
        }
        return { HookAction::Continue() };
    }

    const auto* active = data.As<bool>();
    if (active && !*active) {
        return { HookAction::Continue() };
    }

    const auto* reference = data.As<ZEntityRef>();
    const auto held = entry->hand.empty() ? HeldItemSlots {} : ReadHeldItems(player.m_pInterfaceRef);
    auto slot = HeldHand(held, entity);
    std::string_view slotSource = "inventory";
    if (slot == "unknown" && reference) {
        slot = HeldHand(held, *reference);
    }
    if (slot == "unknown" && entry->nativeName == "OnThrown") {
        std::lock_guard lock(heldMutex_);
        if (observedPlayer_ == player.m_entityRef && GetTickCount64() < nextHandSample_ + 75) {
            slot = HeldHand(observedItems_, entity);
            if (slot == "unknown" && reference) {
                slot = HeldHand(observedItems_, *reference);
            }
            slotSource = "inventory_previous";
        }
    }
    if (entry->scope == PinScope::PlayerOwned && slot == "unknown" && !IsPlayerOwned(entity, player.m_entityRef) &&
        (!reference || *reference != player.m_entityRef)) {
        return { HookAction::Continue() };
    }
    if (entry->scope == PinScope::PlayerNamed || entry->nativeName == "AgilityStart") {
        // The game broadcasts these pins to multiple listeners for one action.
        static std::array<std::atomic<ULONGLONG>, PinEvents.size()> lastEmitted {};
        if (!ShouldEmitPin(lastEmitted[entry - PinEvents.begin()])) {
            return { HookAction::Continue() };
        }
    }

    auto detail = fmt::format("source=pin pin={}", entry->nativeName);
    if (!entry->action.empty()) {
        detail += fmt::format(" action={}", entry->action);
    }
    std::string_view prefix;
    if (!entry->hand.empty()) {
        const auto payload = ReadHand(data);
        auto hand = entry->hand;
        std::string_view source = "pin";
        if (hand == "unknown") {
            if (payload != "unknown") {
                hand = payload;
                source = "payload";
            } else {
                hand = slot;
                source = slot == "unknown" ? "unknown" : slotSource;
            }
        }
        if (entry->nativeName == "ItemUsed") {
            {
                std::lock_guard lock(itemUseMutex_);
                if (itemUsePlayer_ == player.m_pInterfaceRef && GetTickCount64() < itemUse_.completionUntil) {
                    const auto& item = itemUse_.item;
                    const bool sameItem = item && (item == entity || (reference && item == *reference));
                    const bool sameHand = hand != "unknown" && hand == itemUse_.hand;
                    if (sameItem || (!item && sameHand)) {
                        return { HookAction::Continue() };
                    }
                }
            }
            // Keep concurrent uses by different hands independent when the action graph broadcasts completion.
            constexpr std::array<std::string_view, 4> hands = {"left", "right", "both", "unknown"};
            static std::array<std::atomic<ULONGLONG>, hands.size()> lastItemUsed {};
            const auto found = std::ranges::find(hands, hand);
            const auto index = found == hands.end() ? hands.size() - 1 : static_cast<size_t>(found - hands.begin());
            if (!ShouldEmitPin(lastItemUsed[index])) {
                return { HookAction::Continue() };
            }
            detail += " phase=complete";
        }
        detail += fmt::format(" hand={} hand_source={}", hand, source);
        prefix = HandPrefix(hand);
    }
    WriteEvent(entry->event, detail, prefix);
    return { HookAction::Continue() };
}

void HitmanTrueGear::RecordCabinetInteraction(const CabinetInteraction& interaction) {
    const bool closet = interaction.targetKind == CabinetTargetKind::Closet;
    const bool winch = interaction.targetKind == CabinetTargetKind::Winch;
    const bool prop = winch || interaction.targetKind == CabinetTargetKind::OtherProp;
    const bool completed = interaction.kind == CabinetInteractionKind::HandleCompleted;
    constexpr float completeTravel = 1.f;
    bool grabbed = false;
    bool acted = false;
    size_t handIndex = 0;
    {
        std::lock_guard lock(cabinetGripMutex_);
        auto existing = std::ranges::find(cabinetGrips_, interaction.source, &CabinetGrip::source);
        if (completed || interaction.kind == CabinetInteractionKind::HandleEnded) {
            const bool freshCompletion = existing != cabinetGrips_.end() ? !existing->reportedAction : winch;
            if (completed && prop && freshCompletion && interaction.hand && interaction.interpolation &&
                *interaction.interpolation >= completeTravel) {
                handIndex = *interaction.hand == EHeroHand::Left ? 0 : 1;
                acted = true;
            }
            if (existing != cabinetGrips_.end()) {
                *existing = {};
            }
        } else {
            if (interaction.hand) {
                handIndex = *interaction.hand == EHeroHand::Left ? 0 : 1;
            } else if (existing != cabinetGrips_.end()) {
                handIndex = static_cast<size_t>(existing - cabinetGrips_.begin());
            } else {
                return;
            }
            auto& grip = cabinetGrips_[handIndex];
            if (grip.source != interaction.source) {
                if (existing != cabinetGrips_.end()) {
                    *existing = {};
                }
                grip = CabinetGrip{interaction.source};
                grabbed = true;
            }
            if (interaction.kind == CabinetInteractionKind::Interpolation && interaction.interpolation && !grip.reportedAction) {
                // The installed door sequences advance from closed to open as travel increases.
                const float travel = *interaction.interpolation;
                grip.lowestTravel = std::min(grip.lowestTravel.value_or(travel), travel);
                constexpr float openingTravel = 0.05f;
                acted = prop ? travel >= completeTravel : travel - *grip.lowestTravel >= openingTravel;
                grip.reportedAction = acted;
            }
        }
    }

    const std::string_view hand = handIndex == 0 ? "left" : "right";
    if (grabbed) {
        const auto target = winch ? "winch_handle" : prop ? "prop_handle" : closet ? "cabinet_handle" : "container_handle";
        const auto source = prop ? "vr_prop_grip" : "vr_door_grip";
        WriteEvent("Grab", fmt::format("target={} hand={} source={}", target, hand, source), HandPrefix(hand));
    }
    if (acted) {
        if (prop) {
            const auto target = interaction.target ? interaction.target : interaction.source;
            if (ShouldRecordPropAction(target, PropObservation::ExecutedAction)) {
                WriteEvent("Interact", fmt::format("action={} target={} hand={} source=vr_manipulation",
                    winch ? "release_winch" : "manipulate_prop", winch ? "winch" : "prop", hand), HandPrefix(hand));
            }
        } else {
            WriteEvent("Interact", fmt::format("action=open target={} hand={} source=vr_door_motion",
                closet ? "cabinet" : "container", hand), HandPrefix(hand));
        }
    }
}

void HitmanTrueGear::RecordPropButtonInteraction(const PropButtonInteraction& interaction) {
    auto hand = interaction.hand;
    {
        std::lock_guard lock(propActionMutex_);
        const auto now = GetTickCount64();
        if (interaction.signal == PropButtonSignal::HandEntered) {
            if (hand) {
                pendingButtonHands_[*hand == EHeroHand::Left ? 0 : 1] = {interaction.touch, now};
            }
            return;
        }

        constexpr ULONGLONG handMatchWindow = 100;
        const auto matches = [&](const PendingButtonHand& candidate) {
            return candidate.touch == interaction.touch && now - candidate.time <= handMatchWindow;
        };
        const bool left = matches(pendingButtonHands_[0]);
        const bool right = matches(pendingButtonHands_[1]);
        if (!hand && left != right) {
            hand = left ? EHeroHand::Left : EHeroHand::Right;
        }
        for (auto& candidate : pendingButtonHands_) {
            if (candidate.touch == interaction.touch) {
                candidate = {};
            }
        }
    }

    const bool vacuum = interaction.kind == PropActionKind::Vacuum;
    const auto target = vacuum && interaction.target ? interaction.target : interaction.touch;
    const auto observation = vacuum ? PropObservation::ExecutedAction : PropObservation::ButtonPress;
    if (ShouldRecordPropAction(target, observation)) {
        const std::string_view side = hand ? (*hand == EHeroHand::Left ? "left" : "right") : "unknown";
        WriteEvent("Interact", fmt::format("action=press_button target={:?} hand={} source=vr_touch",
            interaction.targetName, side), HandPrefix(side));
    }
}

bool HitmanTrueGear::ShouldRecordPropAction(const ZEntityRef& target, PropObservation observation) {
    std::lock_guard lock(propActionMutex_);
    const auto now = GetTickCount64();
    auto& recent = lastPropActions_[static_cast<size_t>(observation)];
    if (target == recent.target && now - recent.time < 45) {
        return false;
    }
    recent = {target, now};
    return true;
}

void HitmanTrueGear::RecordPropAction(const AcceptedPropAction& action) {
    if (!ShouldRecordPropAction(action.target, PropObservation::ExecutedAction)) {
        return;
    }
    const auto hand = action.hand ? HandName(*action.hand == EHeroHand::Left, *action.hand == EHeroHand::Right) : "unknown";
    const auto kind = action.kind == PropActionKind::Winch ? "release_winch" :
        action.kind == PropActionKind::Vacuum ? "press_button" : "activate_prop";
    auto detail = fmt::format("action={} hand={} action_type={} source=executed_action", kind, hand,
        static_cast<int32_t>(action.type));
    if (action.kind == PropActionKind::Winch) {
        detail += " target=winch";
    } else if (action.kind == PropActionKind::Vacuum) {
        detail += " target=VacuumCleaner";
    }
    if (!action.label.empty()) {
        detail += fmt::format(" label={:?}", action.label.substr(0, 120));
    }
    WriteEvent("Interact", detail, HandPrefix(hand));
}

void HitmanTrueGear::QueuePropAction(const ZEntityRef& emitter, AcceptedPropAction action) {
    std::optional<PendingPropAction> previous;
    {
        std::lock_guard lock(propActionMutex_);
        previous = std::exchange(pendingPropAction_, PendingPropAction{emitter, std::move(action), GetCurrentThreadId()});
    }
    if (previous) {
        RecordPropAction(previous->action);
    }
}

void HitmanTrueGear::FinishPropAction(const ZEntityRef& emitter, std::optional<EHeroHand> hand) {
    std::optional<PendingPropAction> pending;
    {
        std::lock_guard lock(propActionMutex_);
        if (!pendingPropAction_ || (emitter &&
            (pendingPropAction_->emitter != emitter || pendingPropAction_->threadId != GetCurrentThreadId()))) {
            return;
        }
        pending = std::exchange(pendingPropAction_, std::nullopt);
    }
    if (hand) {
        pending->action.hand = hand;
    }
    RecordPropAction(pending->action);
}

void HitmanTrueGear::RecordExplosion(float distance, std::string_view source) {
    if (!std::isfinite(distance) || distance < 0.f) {
        return;
    }

    const auto now = GetTickCount64();
    {
        std::lock_guard lock(explosionMutex_);
        const bool pin = source == "pin";
        const bool alternateSource = source != lastExplosionSource_;
        if (lastExplosionTime_ && now - lastExplosionTime_ < 100 && (pin || alternateSource) &&
            std::abs(distance - lastExplosionDistance_) < (alternateSource ? 0.5f : 0.01f)) {
            return;
        }
        lastExplosionTime_ = now;
        lastExplosionDistance_ = distance;
        lastExplosionSource_ = source;
    }
    const auto detail = source == "pin" ? fmt::format("source=pin pin=ExplosionDistance distance_m={:.2f}", distance)
        : fmt::format("source={} distance_m={:.2f}", source, distance);
    WriteEvent("NearbyExplosion", detail);
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, void, OnRegisterUpdate, ZUpdateEventContainer*,
    const ZDelegate<void(const SGameUpdateEvent&)>& delegate, int priority, EUpdateMode mode) {
    nearbyExplosion_.OnRegistration(delegate, priority, mode);
    return { HookAction::Continue() };
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, void, OnRemoveUpdate, ZUpdateEventContainer*,
    const ZDelegate<void(const SGameUpdateEvent&)>& delegate, int priority, EUpdateMode mode) {
    nearbyExplosion_.OnRemoval(delegate, priority, mode);
    return { HookAction::Continue() };
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, void, OnClearScene, ZEntitySceneContext*, bool) {
    ResetObservation();
    return { HookAction::Continue() };
}

DEFINE_PLUGIN_DETOUR(HitmanTrueGear, void, OnLevelState, ZLevelManager*, ZLevelManager::EGameState state) {
    if (state == ZLevelManager::EGameState::EGS_LoadSaveGame || state == ZLevelManager::EGameState::EGS_Deactivating) {
        ResetObservation();
    }
    return { HookAction::Continue() };
}

DEFINE_ZHM_PLUGIN(HitmanTrueGear)
