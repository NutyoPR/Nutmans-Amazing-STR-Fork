#include <Games/References.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <Systems/PartyDamageSystem.h>
#include <Systems/PvpHostilitySystem.h>
#include <Games/Skyrim/EquipManager.h>
#include <AI/AIProcess.h>
#include <Misc/MiddleProcess.h>
#include <Misc/GameVM.h>
#include <DefaultObjectManager.h>
#include <Forms/BGSOutfit.h>
#include <Forms/TESNPC.h>
#include <Forms/TESFaction.h>
#include <Forms/TESQuest.h>
#include <Components/TESActorBaseData.h>
#include <ExtraData/ExtraFactionChanges.h>
#include <ExtraData/ExtraLeveledCreature.h>
#include <Games/Memory.h>
#include <Combat/CombatController.h>

#include <Events/HealthChangeEvent.h>
#include <Events/InventoryChangeEvent.h>
#include <Events/OutfitChangeEvent.h>
#include <Events/DropItemEvent.h>
#include <Events/ReferencePickUpEvent.h>
#include <Events/MountEvent.h>
#include <Events/DismountEvent.h>
#include <Misc/MountInteraction.h>
#include <Events/DialogueEvent.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Events/HitEvent.h>
#include <Events/PlayerHitEvent.h>
#include <Systems/DamageDiagnostics.h>
#include <Systems/SpawnDiagnostics.h>
#include <Forms/TESObjectWEAP.h>
#include <Events/RemoveSpellEvent.h>

#include <Games/TES.h>
#include <World.h>
#include <Services/CharacterService.h>
#include <Services/CutsceneService.h>
#include <Services/PapyrusService.h>

#include <Forms/ActorValueInfo.h>
#include <Forms/TESRace.h>

#include <Effects/ValueModifierEffect.h>

#include <Games/Skyrim/Misc/InventoryEntry.h>
#include <Games/Skyrim/ExtraData/ExtraCount.h>
#include <Games/Misc/ActorKnowledge.h>

#include <ExtraData/ExtraDataList.h>
#include <ExtraData/ExtraCharge.h>
#include <ExtraData/ExtraCount.h>
#include <ExtraData/ExtraEnchantment.h>
#include <ExtraData/ExtraHealth.h>
#include <ExtraData/ExtraPoison.h>
#include <ExtraData/ExtraSoul.h>
#include <ExtraData/ExtraTextDisplayData.h>
#include <Forms/EnchantmentItem.h>
#include <Forms/AlchemyItem.h>
#include <Forms/SpellItem.h>
#include <Forms/TESShout.h>
#include <Forms/TESObjectCELL.h>

#include <Structs/Skyrim/AnimationGraphDescriptor_BHR_Master.h>

#include <Games/Overrides.h>
#include <Games/Skyrim/BSAnimationGraphManager.h>
#include <Havok/hkbStateMachine.h>
#include <Havok/hkbBehaviorGraph.h>
#include <Havok/bhkCharacterController.h>

#include <ModCompat/BehaviorVar.h>

namespace
{
// AI updates run on job threads, so ownership is resolved when the runner hands the event to the main thread
void QueueActorInventoryChange(InventoryChangeEvent aEvent, TESObjectREFR* apTransferReference = nullptr)
{
    aEvent.IsPlayerTransfer = apTransferReference && apTransferReference == PlayerCharacter::Get();
    World::Get().GetRunner().Trigger(std::move(aEvent));
}
}

#ifdef SAVE_STUFF

#include <Games/Skyrim/SaveLoad.h>
#include "Actor.h"

void Actor::Save_Reversed(const uint32_t aChangeFlags, Buffer::Writer& aWriter)
{
    BGSSaveFormBuffer buffer;

    Save(&buffer);

    AIProcess* pProcess = currentProcess;
    const int32_t handlerId = pProcess != nullptr ? pProcess->handlerId : -1;

    aWriter.WriteBytes((uint8_t*)&handlerId, 4); // TODO: is this needed ?
    aWriter.WriteBytes((uint8_t*)&flags1, 4);

    //     if (!handlerId
    //         && (uint8_t)AIProcess::GetBoolInSubStructure(pProcess))
    //     {
    //         Actor::SaveSkinFar(this);
    //     }

    TESObjectREFR::Save_Reversed(aChangeFlags, aWriter);

    if (pProcess)
        ; // Skyrim saves the process manager state, but we don't give a shit so skip !

    aWriter.WriteBytes((uint8_t*)&unk194, 4);
    aWriter.WriteBytes((uint8_t*)&headTrackingUpdateDelay, 4);
    aWriter.WriteBytes((uint8_t*)&unk9C, 4);
    // We skip 0x180 as it's not something we care about, some timer related data

    aWriter.WriteBytes((uint8_t*)&unk98, 4);
    // skip A8 - related to timers
    // skip AC - related to timers as well
    aWriter.WriteBytes((uint8_t*)&unkB0, 4);
    // skip E4 - never seen this used
    // skip E8 - same as E4
    aWriter.WriteBytes((uint8_t*)&unk84, 4);
    aWriter.WriteBytes((uint8_t*)&unkA4, 4);
    // skip baseForm->weight
    // skip 12C

    // Save actor state sub_6F0FB0
}

#endif

TP_THIS_FUNCTION(TRemoveSpell, bool, Actor, MagicItem*);
TP_THIS_FUNCTION(TCharacterConstructor, Actor*, Actor);
TP_THIS_FUNCTION(TCharacterConstructor2, Actor*, Actor, uint8_t aUnk);
TP_THIS_FUNCTION(TCharacterDestructor, Actor*, Actor);
TP_THIS_FUNCTION(TAddInventoryItem, void, Actor, TESBoundObject* apItem, ExtraDataList* apExtraData, int32_t aCount, TESObjectREFR* apOldOwner);
TP_THIS_FUNCTION(TPickUpObject, void*, Actor, TESObjectREFR* apObject, int32_t aCount, bool aUnk1, float aUnk2);
TP_THIS_FUNCTION(TDropObject, void*, Actor, void* apResult, TESBoundObject* apObject, ExtraDataList* apExtraData, int32_t aCount, NiPoint3* apLocation, NiPoint3* apRotation);
TP_THIS_FUNCTION(TGetDisarmableWeapon, void*, Actor);
TP_THIS_FUNCTION(TDisarm, bool, Actor, Actor* apCaster);
TP_THIS_FUNCTION(TDisarmEffectStart, void, ActiveEffect);
using TDisarmEffectCheck = bool(void** apArgs);
TP_THIS_FUNCTION(TIsHostileToActor, bool, Actor, Actor* apTarget);
TP_THIS_FUNCTION(TCheckValidTarget, bool, Actor, TESObjectREFR* apTarget);
using TApplyHazardToPlayer = uint64_t(void** apContext, void* apPlayerHandle);
TP_THIS_FUNCTION(TSetPosition, char, Actor, NiPoint3& acPosition);
TP_THIS_FUNCTION(TActorProcess, char, Actor, float aValue);

using TGetLocation = TESForm*(TESForm*);
static TGetLocation* FUNC_GetActorLocation;

TCharacterConstructor* RealCharacterConstructor;
TCharacterConstructor2* RealCharacterConstructor2;
TCharacterDestructor* RealCharacterDestructor;

static TRemoveSpell* RealRemoveSpell = nullptr;
static TAddInventoryItem* RealAddInventoryItem = nullptr;
static TPickUpObject* RealPickUpObject = nullptr;
static TDropObject* RealDropObject = nullptr;
static TGetDisarmableWeapon* RealGetDisarmableWeapon = nullptr;
static TDisarm* RealDisarm = nullptr;
static TDisarmEffectStart* RealDisarmEffectStart = nullptr;
static TDisarmEffectCheck* RealDisarmEffectCheck = nullptr;
static TIsHostileToActor* RealIsHostileToActor = nullptr;
static TCheckValidTarget* RealCheckValidTarget = nullptr;
static TApplyHazardToPlayer* RealApplyHazardToPlayer = nullptr;
static TSetPosition* RealSetPosition = nullptr;
static TActorProcess* RealActorProcess = nullptr;

float Actor::GetSpeed() noexcept
{
    static BSFixedString speedSampledStr("SpeedSampled");
    float speed = 0.f;
    animationGraphHolder.GetVariableFloat(&speedSampledStr, &speed);

    return speed;
}

void Actor::SetSpeed(float aSpeed) noexcept
{
    static BSFixedString speedSampledStr("SpeedSampled");
    animationGraphHolder.SetVariableFloat(&speedSampledStr, aSpeed);
}

TESNPC* Actor::GetLeveledPick() const noexcept
{
    const auto* pExtra = static_cast<ExtraLeveledCreature*>(extraData.GetByType(ExtraDataType::LeveledCreature));
    TESActorBase* pTemplate = pExtra ? pExtra->templateBase : nullptr;
    if (!pTemplate || pTemplate->formType != FormType::Npc || pTemplate->IsTemporary())
        return nullptr;

    return static_cast<TESNPC*>(pTemplate);
}

uint16_t Actor::GetLevel() const noexcept
{
    TP_THIS_FUNCTION(TGetLevel, uint16_t, const Actor);
    POINTER_SKYRIMSE(TGetLevel, s_getLevel, 37334);
    return TiltedPhoques::ThisCall(s_getLevel, this);
}

void Actor::ForcePosition(const NiPoint3& acPosition) noexcept
{
    ScopedReferencesOverride recursionGuard;

    bool updateController = true;
    if (GetExtension()->IsRemote() && currentProcess)
    {
        if (auto* pController = currentProcess->GetCharController())
        {
            // A newly created controller may be positioned before ActorProcess.
            // Both SetPositionImpl and the following velocity reset need a step
            updateController = pController->UpdateStepTiming();
        }
    }

    // With no usable step yet, update the reference/3D now; interpolation will
    // catch the controller up once physics timing becomes available
    SetPosition(acPosition, updateController);
}

void Actor::QueueUpdate() noexcept
{
    auto* pSetting = INISettingCollection::Get()->GetSetting("bUseFaceGenPreprocessedHeads:General");
    const auto originalValue = pSetting->data;
    pSetting->data = 0;

    TP_THIS_FUNCTION(TQueueUpdate, void, Actor, bool);
    POINTER_SKYRIMSE(TQueueUpdate, QueueUpdate, 40255);

    TiltedPhoques::ThisCall(QueueUpdate, this, true);

    pSetting->data = originalValue;
}

GamePtr<Actor> Actor::Create(TESNPC* apBaseForm) noexcept
{
    auto pActor = New();
    // Prevent saving
    pActor->SetSkipSaveFlag(true);
    pActor->GetExtension()->SetRemote(true);

    const auto pPlayer = static_cast<Actor*>(GetById(0x14));
    auto pCell = pPlayer->parentCell;
    const auto pWorldSpace = pPlayer->GetWorldSpace();

    pActor->SetLevelMod(4);
    pActor->MarkChanged(0x40000000);
    pActor->SetParentCell(pCell);
    pActor->SetObjectReference(apBaseForm);

    auto position = pPlayer->position;
    auto rotation = pPlayer->rotation;

    if (pCell && !(pCell->cellFlags & 1))
        pCell = nullptr;

    // A failed placement leaves this actor without a form ID or handle. Returning its only GamePtr
    // reference would free it while callers may still queue engine work against the raw pointer.
    const uint32_t cRefHandle = ModManager::Get()->Spawn(position, rotation, pCell, pWorldSpace, pActor);
    if (cRefHandle == 0 || pActor->formID == 0)
    {
        spdlog::error("Actor::Create: failed to place actor with base form {:X}", apBaseForm ? apBaseForm->formID : 0);
        return {};
    }

    pActor->ForcePosition(position);

    pActor->GetMagicCaster(MagicSystem::CastingSource::LEFT_HAND);
    pActor->GetMagicCaster(MagicSystem::CastingSource::RIGHT_HAND);
    pActor->GetMagicCaster(MagicSystem::CastingSource::OTHER);

    pActor->flags &= 0xFFDFFFFF;

    return pActor;
}

GamePtr<Actor> Actor::Spawn(uint32_t aBaseFormId) noexcept
{
    TESNPC* pNpc = Cast<TESNPC>(TESForm::GetById(aBaseFormId));
    return Actor::Create(pNpc);
}

void Actor::SetLevelMod(uint32_t aLevel) noexcept
{
    TP_THIS_FUNCTION(TActorSetLevelMod, void, ExtraDataList, uint32_t);
    POINTER_SKYRIMSE(TActorSetLevelMod, realSetLevelMod, 11806);

    const auto pExtraDataList = &extraData;

    TiltedPhoques::ThisCall(realSetLevelMod, pExtraDataList, aLevel);
}

ActorExtension* Actor::GetExtension() noexcept
{
    if (AsExActor())
    {
        return static_cast<ActorExtension*>(AsExActor());
    }

    if (AsExPlayerCharacter())
    {
        return static_cast<ActorExtension*>(AsExPlayerCharacter());
    }

    return nullptr;
}

ExActor* Actor::AsExActor() noexcept
{
    if (formType == Type && this != PlayerCharacter::Get())
        return static_cast<ExActor*>(this);

    return nullptr;
}

ExPlayerCharacter* Actor::AsExPlayerCharacter() noexcept
{
    if (this == PlayerCharacter::Get())
        return static_cast<ExPlayerCharacter*>(this);

    return nullptr;
}

extern thread_local bool g_forceAnimation;
extern thread_local int g_forcedActionResult;

void Actor::SetWeaponDrawnEx(bool aDraw) noexcept
{
    spdlog::debug("Setting weapon drawn: {:X}:{}, current state: {}", formID, aDraw, actorState.IsWeaponDrawn());

    // When the actor already reports the requested state, the internal weapon state is flipped so that
    // the native call re-issues the draw/sheathe action and the animation is forced again.
    const bool alreadyMatching = actorState.IsWeaponDrawn() == aDraw;
    if (alreadyMatching)
    {
        actorState.SetWeaponDrawn(!aDraw);

        spdlog::debug("Setting weapon drawn after update: {:X}:{}, current state: {}", formID, aDraw, actorState.IsWeaponDrawn());
    }

    g_forcedActionResult = -1;
    g_forceAnimation = true;
    SetWeaponDrawn(aDraw);
    g_forceAnimation = false;

    if (alreadyMatching && g_forcedActionResult != 1)
    {
        // The behavior graph refused the forced action (for example "Unequip" while already sheathed), or
        // no action was issued. Without this the actor stays in a transitional state (wants to sheathe /
        // wants to draw) that the graph never completes, and once it gains ownership its AI can no longer
        // draw the weapon (#810). Restore the stable state that was requested instead.
        actorState.SetWeaponDrawn(aDraw);

        spdlog::debug("Forced weapon draw action refused, restoring state: {:X}:{}, current state: {}", formID, aDraw, actorState.IsWeaponDrawn());
    }
}

thread_local bool s_execInitPackage = false;

void Actor::SetPackage(TESPackage* apPackage) noexcept
{
    s_execInitPackage = true;
    PutCreatedPackage(apPackage);
    s_execInitPackage = false;
}

void Actor::SetPlayerRespawnMode(bool aSet) noexcept
{
    SetEssentialEx(aSet);
    // Makes the player go in an unrecoverable bleedout state
    SetNoBleedoutRecovery(aSet);

    if (formID != 0x14)
    {
        auto pPlayerFaction = Cast<TESFaction>(TESForm::GetById(0xDB1));
        SetFactionRank(pPlayerFaction, 1);
    }
}

void Actor::SetEssentialEx(bool aSet) noexcept
{
    SetEssential(aSet);
    TESNPC* pBase = Cast<TESNPC>(baseForm);
    if (pBase)
        pBase->actorData.SetEssential(aSet);
}

void Actor::SetNoBleedoutRecovery(bool aSet) noexcept
{
    TP_THIS_FUNCTION(TSetNoBleedoutRecovery, void, Actor, bool);
    POINTER_SKYRIMSE(TSetNoBleedoutRecovery, s_setNoBleedoutRecovery, 38533);
    TiltedPhoques::ThisCall(s_setNoBleedoutRecovery, this, aSet);
}

void Actor::SetLifeState(uint32_t aLifeState) noexcept
{
    TP_THIS_FUNCTION(TSetLifeState, void, Actor, uint32_t);
    POINTER_SKYRIMSE(TSetLifeState, s_setLifeState, 37612);
    TiltedPhoques::ThisCall(s_setLifeState, this, aLifeState);
}

void Actor::DispelAllSpells(bool aNow) noexcept
{
    magicTarget.DispelAllSpells(aNow);
}

bool Actor::IsInCombat() const noexcept
{
    PAPYRUS_FUNCTION(bool, Actor, IsInCombat);
    return s_pIsInCombat(this);
}

Actor* Actor::GetCombatTarget() const noexcept
{
    PAPYRUS_FUNCTION(Actor*, Actor, GetCombatTarget);
    return s_pGetCombatTarget(this);
}

// TODO: this is a really hacky solution.
// The internal targeting system should be disabled instead.
void Actor::StartCombatEx(Actor* apTarget) noexcept
{
    if (GetCombatTarget() != apTarget)
    {
        StopCombat();
        StartCombat(apTarget);
    }
}

void Actor::SetCombatTargetEx(Actor* apTarget) noexcept
{
    if (pCombatController)
        pCombatController->SetTarget(apTarget);
}

void Actor::StartCombat(Actor* apTarget) noexcept
{
    PAPYRUS_FUNCTION(void, Actor, StartCombat, Actor*);
    s_pStartCombat(this, apTarget);
}

void Actor::StopCombat() noexcept
{
    PAPYRUS_FUNCTION(void, Actor, StopCombat);
    s_pStopCombat(this);
}

bool Actor::IsInFaction(TESFaction* apFaction) const noexcept
{
    PAPYRUS_FUNCTION(bool, Actor, IsInFaction, TESFaction*);
    return s_pIsInFaction(this, apFaction);
}

// The factions are read the way the game collects them before it looks for the actor's vendor faction (37383,
// 14067ed10 in 1.7.104): the base NPC's factions with a rank other than -1, then ExtraFactionChanges, where rank -1
// takes the actor out of a faction. The game then also checks the vendor's hours, location and conditions, which only
// say whether the shop is open now.
bool Actor::IsVendor() const noexcept
{
    const auto* pChanges = Cast<ExtraFactionChanges>(extraData.GetByType(ExtraDataType::Faction));

    const auto findChange = [pChanges](const TESFaction* apFaction) -> const ExtraFactionChanges::Entry*
    {
        if (!pChanges)
            return nullptr;

        for (uint32_t i = 0; i < pChanges->entries.length; ++i)
        {
            if (pChanges->entries[i].faction == apFaction)
                return &pChanges->entries[i];
        }
        return nullptr;
    };

    if (const auto* pNpc = Cast<TESNPC>(baseForm))
    {
        const auto& cFactions = pNpc->actorData.factions;
        for (uint32_t i = 0; i < cFactions.length; ++i)
        {
            const TESFaction* pFaction = cFactions[i].faction;
            if (!pFaction || !(pFaction->factionFlags & TESFaction::kVendorFlag))
                continue;

            const auto* pChange = findChange(pFaction);
            if ((pChange ? pChange->rank : cFactions[i].rank) != -1)
                return true;
        }
    }

    if (pChanges)
    {
        for (uint32_t i = 0; i < pChanges->entries.length; ++i)
        {
            const auto& cEntry = pChanges->entries[i];
            if (cEntry.faction && (cEntry.faction->factionFlags & TESFaction::kVendorFlag) && cEntry.rank != -1)
                return true;
        }
    }

    return false;
}

void Actor::SetCriticalStage(uint32_t aStage) noexcept
{
    PAPYRUS_FUNCTION(void, Actor, SetCriticalStage, int);
    s_pSetCriticalStage(this, static_cast<int>(aStage));
}

bool Actor::RemoveSpell(MagicItem* apSpell) noexcept
{
    if (!apSpell)
    {
        spdlog::error(__FUNCTION__ ": apSpell is null");
        return false;
    }
    // spdlog::info(__FUNCTION__ ": removing: {} from actor: {}", apSpell->formID, formID);
    return TiltedPhoques::ThisCall(RealRemoveSpell, this, apSpell);
}

bool Actor::HasPerk(uint32_t aPerkFormId) const noexcept
{
    return GetPerkRank(aPerkFormId) != 0;
}

uint8_t Actor::GetPerkRank(uint32_t aPerkFormId) const noexcept
{
    BGSPerk* pPerk = Cast<BGSPerk>(TESForm::GetById(aPerkFormId));
    if (!pPerk)
        return 0;

    TP_THIS_FUNCTION(TGetPerkRank, uint8_t, const Actor, BGSPerk*);
    POINTER_SKYRIMSE(TGetPerkRank, getPerkRank, 37698);

    return TiltedPhoques::ThisCall(getPerkRank, this, pPerk);
}

bool TP_MAKE_THISCALL(HookRemoveSpell, Actor, MagicItem* apSpell)
{
    bool result = TiltedPhoques::ThisCall(RealRemoveSpell, apThis, apSpell);
    if (apThis->GetExtension()->IsLocalPlayer() && result)
    {
        //spdlog::info(__FUNCTION__ ": spell: {}, ID: {} from local player", apSpell->GetName() , apSpell->formID);
       RemoveSpellEvent removalEvent;

        removalEvent.TargetId = apThis->formID;
        removalEvent.SpellId = apSpell->formID;
        World::Get().GetRunner().Trigger(removalEvent);
    }

    return result;
}

namespace
{
// Diagnostic for characters constructed or loaded without a valid form ID.
// Every loaded character is constructed with form ID 0 and gets its ID later, so the constructors log at debug only.
void LogFormIdZeroActor(const char* acpWhere, const Actor* apActor, spdlog::level::level_enum aLevel = spdlog::level::warn) noexcept
{
    if (!spdlog::should_log(aLevel))
        return;

    void* frames[24]{};
    const USHORT cCount = RtlCaptureStackBackTrace(1, static_cast<DWORD>(std::size(frames)), frames, nullptr);
    std::string stack;
    for (USHORT i = 0; i < cCount; ++i)
    {
        HMODULE hModule = nullptr;
        char moduleName[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(frames[i]), &hModule) && hModule)
        {
            char path[MAX_PATH]{};
            if (GetModuleFileNameA(hModule, path, MAX_PATH))
            {
                const char* cpName = std::strrchr(path, '\\');
                strncpy_s(moduleName, cpName ? cpName + 1 : path, _TRUNCATE);
            }
        }
        const auto cOffset = hModule ? reinterpret_cast<uintptr_t>(frames[i]) - reinterpret_cast<uintptr_t>(hModule) : reinterpret_cast<uintptr_t>(frames[i]);
        stack += fmt::format(" {}+{:X}", moduleName, cOffset);
    }
    const auto* pNpc = Cast<TESNPC>(apActor->baseForm);
    spdlog::log(aLevel, "[FormIdZeroActor] {}: actor {}, base {:X} ({}), parent cell {}, flags {:X}, thread {}, stack:{}", acpWhere, fmt::ptr(apActor),
                 apActor->baseForm ? apActor->baseForm->formID : 0, pNpc && pNpc->fullName.value.AsAscii() ? pNpc->fullName.value.AsAscii() : "", fmt::ptr(apActor->parentCell),
                 apActor->flags, GetCurrentThreadId(), stack);
}
} // namespace
Actor* TP_MAKE_THISCALL(HookCharacterConstructor, Actor)
{
    TP_EMPTY_HOOK_PLACEHOLDER;

    TiltedPhoques::ThisCall(RealCharacterConstructor, apThis);

    if (apThis->formID == 0)
        LogFormIdZeroActor("Character constructor", apThis, spdlog::level::debug);

    return apThis;
}

Actor* TP_MAKE_THISCALL(HookCharacterConstructor2, Actor, uint8_t aUnk)
{
    TP_EMPTY_HOOK_PLACEHOLDER;

    TiltedPhoques::ThisCall(RealCharacterConstructor2, apThis, aUnk);

    if (apThis->formID == 0)
        LogFormIdZeroActor("Character constructor 2", apThis, spdlog::level::debug);

    return apThis;
}

Actor* TP_MAKE_THISCALL(HookCharacterDestructor, Actor)
{
    TP_EMPTY_HOOK_PLACEHOLDER;

    auto pExtension = apThis->GetExtension();

    if (pExtension)
    {
        pExtension->~ActorExtension();
    }

    TiltedPhoques::ThisCall(RealCharacterDestructor, apThis);

    return apThis;
}

GamePtr<Actor> Actor::New() noexcept
{
    auto* const pActor = Memory::Allocate<Actor>();

    TiltedPhoques::ThisCall(RealCharacterConstructor, pActor);

    return {pActor};
}

void Actor::InterruptCast(bool abRefund) noexcept
{
    TP_THIS_FUNCTION(TInterruptCast, void, Actor, bool abRefund);

    POINTER_SKYRIMSE(TInterruptCast, s_interruptCast, 38757);

    TiltedPhoques::ThisCall(s_interruptCast, this, abRefund);
}

TESForm* Actor::GetEquippedWeapon(uint32_t aSlotId) const noexcept
{
    if (currentProcess && currentProcess->middleProcess)
    {
        auto pMiddleProcess = currentProcess->middleProcess;

        if (aSlotId == 0 && pMiddleProcess->leftEquippedObject)
            return pMiddleProcess->leftEquippedObject->pObject;

        else if (aSlotId == 1 && pMiddleProcess->rightEquippedObject)
            return pMiddleProcess->rightEquippedObject->pObject;
    }

    return nullptr;
}

TESForm* Actor::GetEquippedAmmo() const noexcept
{
    if (currentProcess && currentProcess->middleProcess && currentProcess->middleProcess->ammoEquippedObject)
    {
        // TODO: rtti cast to check if is ammo object? or actually, just call AIProcess::GetCurrentAmmo()
        return currentProcess->middleProcess->ammoEquippedObject->pObject;
    }

    return nullptr;
}

// Get owner of a summon or raised corpse
Actor* Actor::GetCommandingActor() const noexcept
{
    if (currentProcess && currentProcess->middleProcess && currentProcess->middleProcess->commandingActor)
    {
        auto handle = currentProcess->middleProcess->commandingActor.handle;
        auto* pOwner = Cast<Actor>(TESObjectREFR::GetByHandle(handle.iBits));
        return pOwner;
    }

    return nullptr;
}

// Get owner of a summon or raised corpse
void Actor::SetCommandingActor(BSPointerHandle<TESObjectREFR> aCommandingActor) noexcept
{
    if (currentProcess && currentProcess->middleProcess)
    {
        currentProcess->middleProcess->commandingActor = aCommandingActor;
        flags2 |= ActorFlags::IS_COMMANDED_ACTOR;
    }
}

bool Actor::IsPlayerSummon() const noexcept
{
    const Actor* pCommandingActor = GetCommandingActor();
    return pCommandingActor && pCommandingActor->formID == 0x14;
}

bool Actor::IsPvpDisarmedBy(Actor* apCaster) noexcept
{
    return apCaster && GetExtension()->IsLocalPlayer() && apCaster->GetExtension()->IsRemotePlayer()
        && World::Get().GetServerSettings().PvpEnabled;
}

TESForm* Actor::GetCurrentLocation()
{
    // we use the safe function which also
    // checks the form type
    return FUNC_GetActorLocation(this);
}

Factions Actor::GetFactions() const noexcept
{
    Factions result;

    auto& modSystem = World::Get().GetModSystem();

    auto* pNpc = Cast<TESNPC>(baseForm);
    if (pNpc)
    {
        auto& factions = pNpc->actorData.factions;

        for (auto i = 0u; i < factions.length; ++i)
        {
            Faction faction;

            modSystem.GetServerModId(factions[i].faction->formID, faction.Id);
            faction.Rank = factions[i].rank;

            result.NpcFactions.push_back(faction);
        }
    }

    auto* pChanges = Cast<ExtraFactionChanges>(extraData.GetByType(ExtraDataType::Faction));
    if (pChanges)
    {
        for (auto i = 0u; i < pChanges->entries.length; ++i)
        {
            Faction faction;

            modSystem.GetServerModId(pChanges->entries[i].faction->formID, faction.Id);
            faction.Rank = pChanges->entries[i].rank;

            result.ExtraFactions.push_back(faction);
        }
    }

    return result;
}

ActorValues Actor::GetEssentialActorValues() const noexcept
{
    ActorValues actorValues;

    int essentialValues[] = {ActorValueInfo::kHealth, ActorValueInfo::kStamina, ActorValueInfo::kMagicka};
    for (auto i : essentialValues)
    {
        float value = actorValueOwner.GetValue(i);
        actorValues.ActorValuesList.insert({i, value});
        float maxValue = actorValueOwner.GetPermanentValue(i);
        actorValues.ActorMaxValuesList.insert({i, maxValue});
    }

    return actorValues;
}

float Actor::GetActorValue(uint32_t aId) const noexcept
{
    return actorValueOwner.GetValue(aId);
}

float Actor::GetActorPermanentValue(uint32_t aId) const noexcept
{
    return actorValueOwner.GetPermanentValue(aId);
}

void Actor::SetActorValue(uint32_t aId, float aValue) noexcept
{
    actorValueOwner.SetValue(aId, aValue);
}

void Actor::ForceActorValue(ActorValueOwner::ForceMode aMode, uint32_t aId, float aValue) noexcept
{
    float initialValue = aMode == ActorValueOwner::ForceMode::PERMANENT 
                         ? GetActorPermanentValue(aId)
                         : GetActorValue(aId);

    if (aValue == initialValue)
        return;

    actorValueOwner.ForceCurrent(aMode, aId, aValue - initialValue);
}

Inventory Actor::GetActorInventory() const noexcept
{
    Inventory inventory = GetInventory();

    inventory.CurrentMagicEquipment = GetMagicEquipment();

    return inventory;
}

MagicEquipment Actor::GetMagicEquipment() const noexcept
{
    MagicEquipment equipment;

    auto& modSystem = World::Get().GetModSystem();

    uint32_t mainId = magicItems[0] ? magicItems[0]->formID : 0;
    modSystem.GetServerModId(mainId, equipment.LeftHandSpell);

    uint32_t secondaryId = magicItems[1] ? magicItems[1]->formID : 0;
    modSystem.GetServerModId(secondaryId, equipment.RightHandSpell);

    uint32_t shoutId = equippedShout ? equippedShout->formID : 0;
    modSystem.GetServerModId(shoutId, equipment.Shout);

    return equipment;
}

Inventory Actor::GetEquipment() const noexcept
{
    Inventory inventory = GetInventory();
    inventory.RemoveByFilter([](const auto& entry) { return !entry.IsWorn(); });
    inventory.CurrentMagicEquipment = GetMagicEquipment();
    return inventory;
}

int32_t Actor::GetGoldAmount() const noexcept
{
    TP_THIS_FUNCTION(TGetGoldAmount, int32_t, const Actor);
    POINTER_SKYRIMSE(TGetGoldAmount, s_getGoldAmount, 37527);
    return TiltedPhoques::ThisCall(s_getGoldAmount, this);
}

void Actor::SetActorInventory(const Inventory& acInventory) noexcept
{
    spdlog::info("Setting inventory for actor {:X}", formID);

    // The UnEquipAll() that used to be here is redundant,
    // as RemoveAllItems() unequips every item if needed.
    // Placing this UnEquipAll() here seems to trigger a Skyrim bug/race.

    Inventory currentInventory = GetActorInventory();
    SpawnDiagnostics::OnInventoryApplied(this, currentInventory, acInventory);

    if (!this->GetExtension()->IsPlayer() && currentInventory.ContainsQuestItems())
        SetInventoryRetainingQuestItems(currentInventory, acInventory);
    else
        SetInventory(acInventory);

    SetMagicEquipment(acInventory.CurrentMagicEquipment);
}

void Actor::SetMagicEquipment(const MagicEquipment& acEquipment) noexcept
{
    auto* pEquipManager = EquipManager::Get();
    auto& modSystem = World::Get().GetModSystem();

    // The owner may have magic from a mod this client doesn't have (e.g. a power a werewolf mod
    // equips after transforming back). Such ids resolve to 0, and equipping a null form leaves the
    // actor with an empty hand/voice entry that combat AI dereferences later (crash in
    // Actor::VisitSpells while building the combat inventory). Skip anything that doesn't resolve.
    const auto equipHandSpell = [&](const GameId& acSpellId, uint32_t aSlot, const char* apHand)
    {
        const uint32_t cSpellId = modSystem.GetGameId(acSpellId);
        auto* pSpell = Cast<MagicItem>(TESForm::GetById(cSpellId));
        if (!pSpell)
        {
            spdlog::warn(
                "Actor {:X}: skipping {} hand spell {:X}:{:X}, not a spell on this client (missing mod?)", formID, apHand, acSpellId.ModId, acSpellId.BaseId);
            return;
        }

        spdlog::debug("Setting {} hand spell: {:X}", apHand, cSpellId);
        pEquipManager->EquipSpell(this, pSpell, aSlot);
    };

    if (acEquipment.LeftHandSpell)
        equipHandSpell(acEquipment.LeftHandSpell, 0, "left");

    if (acEquipment.RightHandSpell)
        equipHandSpell(acEquipment.RightHandSpell, 1, "right");

    if (acEquipment.Shout)
    {
        const uint32_t cShoutId = modSystem.GetGameId(acEquipment.Shout);
        TESForm* pShout = TESForm::GetById(cShoutId);

        // The voice slot holds either a shout or a power (a spell)
        if (!Cast<TESShout>(pShout) && !Cast<MagicItem>(pShout))
        {
            spdlog::warn(
                "Actor {:X}: skipping shout/power {:X}:{:X}, not a shout or power on this client (missing mod?)", formID, acEquipment.Shout.ModId,
                acEquipment.Shout.BaseId);
        }
        else
        {
            spdlog::debug("Setting shout: {:X}", cShoutId);
            pEquipManager->EquipShout(this, pShout);
        }
    }
}

void Actor::SetActorValues(const ActorValues& acActorValues) noexcept
{
    for (auto& value : acActorValues.ActorMaxValuesList)
        ForceActorValue(ActorValueOwner::ForceMode::PERMANENT, value.first, value.second);

    for (auto& value : acActorValues.ActorValuesList)
        ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, value.first, value.second);
}

void Actor::SetFactions(const Factions& acFactions) noexcept
{
    RemoveFromAllFactions();

    auto& modSystem = World::Get().GetModSystem();

    for (auto& entry : acFactions.NpcFactions)
    {
        auto pForm = GetById(modSystem.GetGameId(entry.Id));
        auto pFaction = Cast<TESFaction>(pForm);
        if (pFaction)
        {
            SetFactionRank(pFaction, entry.Rank);
        }
    }

    for (auto& entry : acFactions.ExtraFactions)
    {
        auto pForm = GetById(modSystem.GetGameId(entry.Id));
        auto pFaction = Cast<TESFaction>(pForm);
        if (pFaction)
        {
            SetFactionRank(pFaction, entry.Rank);
        }
    }
}

void Actor::SetFactionRank(const TESFaction* apFaction, int8_t aRank) noexcept
{
    TP_THIS_FUNCTION(TSetFactionRankInternal, void, Actor, const TESFaction*, int8_t);

    POINTER_SKYRIMSE(TSetFactionRankInternal, s_setFactionRankInternal, 37677);

    TiltedPhoques::ThisCall(s_setFactionRankInternal, this, apFaction, aRank);
}

void Actor::SetPlayerTeammate(bool aSet) noexcept
{
    TP_THIS_FUNCTION(TSetPlayerTeammate, void, Actor, bool aSet, bool abCanDoFavor);
    POINTER_SKYRIMSE(TSetPlayerTeammate, setPlayerTeammate, 37717);
    return TiltedPhoques::ThisCall(setPlayerTeammate, this, aSet, true);
}

void Actor::UnEquipAll() noexcept
{
    EquipManager::Get()->UnequipAll(this);

    // Taken from skyrim's code shouts can be two form types apparently
    if (equippedShout && ((int)equippedShout->formType - 41) <= 1)
    {
        EquipManager::Get()->UnEquipShout(this, equippedShout);
        equippedShout = nullptr;
    }
}

void Actor::RemoveFromAllFactions() noexcept
{
    PAPYRUS_FUNCTION(void, Actor, RemoveFromAllFactions);

    s_pRemoveFromAllFactions(this);
}

TP_THIS_FUNCTION(TInitiateMountPackage, bool, Actor, Actor* apMount);
static TInitiateMountPackage* RealInitiateMountPackage = nullptr;

bool Actor::InitiateMountPackage(Actor* apMount) noexcept
{
    return TiltedPhoques::ThisCall(RealInitiateMountPackage, this, apMount);
}

void Actor::GenerateMagicCasters() noexcept
{
    using CS = MagicSystem::CastingSource;

    for (int i = 0; i < 4; i++)
    {
        if (casters[i] == nullptr)
            casters[i] = Cast<ActorMagicCaster>(GetMagicCaster(static_cast<CS>(i)));
    }
}

bool Actor::IsDead() const noexcept
{
    PAPYRUS_FUNCTION(bool, Actor, IsDead);

    return s_pIsDead(this);
}

bool Actor::IsDragon() const noexcept
{
    const ActorExtension* pExtension = const_cast<Actor*>(this)->GetExtension();
    return BehaviorVar::IsDragon(pExtension->GraphDescriptorHash);
}

TP_THIS_FUNCTION(TUpdateEssentialFlags, void, Actor);
static TUpdateEssentialFlags* RealUpdateEssentialFlags = nullptr;

// The actor KillMortal is killing
static thread_local Actor* s_pMortalKill = nullptr;

// Sets the actor's essential and protected flags again from its base and its quest aliases. KillImpl does this first.
void TP_MAKE_THISCALL(HookUpdateEssentialFlags, Actor)
{
    TiltedPhoques::ThisCall(RealUpdateEssentialFlags, apThis);
    // Not on a dying or dead NPC either: the engine turns those back into downed ones while they're essential.
    const uint32_t cLifeState = apThis->actorState.GetLifeState();
    if (apThis == s_pMortalKill || ((cLifeState == 1 || cLifeState == 2) && !apThis->GetExtension()->IsPlayer()))
        apThis->SetMortal();
}

void Actor::KillMortal() noexcept
{
    // KillImpl does nothing to an actor that is down. The game's own script kill gets it up first too.
    if (actorState.IsEssentialDown())
        SetLifeState(0);

    s_pMortalKill = this;
    Kill();
    s_pMortalKill = nullptr;
}

void Actor::Kill() noexcept
{
    // Never kill players
    ActorExtension* pExtension = GetExtension();
    if (pExtension->IsPlayer())
        return;

    // TODO: these args are kind of bogus of course
    KillImpl(nullptr, 100.f, true, true);

    // Papyrus kill will not go through if it is queued by a kill move
    /*
    PAPYRUS_FUNCTION(void, Actor, Kill, void*);
    s_pKill(this, NULL);
    */
}

void Actor::Reset() noexcept
{
    using ObjectReference = TESObjectREFR;

    PAPYRUS_FUNCTION(void, ObjectReference, Reset, int, TESObjectREFR*);

    s_pReset(this, 0, nullptr);
}

bool Actor::PlayIdle(TESIdleForm* apIdle) noexcept
{
    PAPYRUS_FUNCTION(bool, Actor, PlayIdle, TESIdleForm*);
    return s_pPlayIdle(this, apIdle);
}

// Checked in the 1.7.104 executable with Ghidra: the Papyrus native (140a01640) has a case for the player and queues a call of
// this function (1406867d0) for the main thread, with the same second argument.
void Actor::MoveToPackageLocation() noexcept
{
    TP_THIS_FUNCTION(TMoveToPackageLocation, void, Actor, bool);
    POINTER_SKYRIMSE(TMoveToPackageLocation, s_moveToPackageLocation, 37471);
    TiltedPhoques::ThisCall(s_moveToPackageLocation, this, false);
}

void Actor::Respawn() noexcept
{
    Resurrect(false);
    Reset();
}

bool Actor::IsVampireLord() const noexcept
{
    return race && race->formID == 0x200283A;
}

extern thread_local bool g_forceAnimation;

void Actor::FixVampireLordModel() noexcept
{
    TESBoundObject* pLordArmor = Cast<TESBoundObject>(TESForm::GetById(0x2011a84));
    if (!pLordArmor)
        return;

    {
        ScopedInventoryOverride _;
        AddObjectToContainer(pLordArmor, nullptr, 1, nullptr);
    }

    EquipManager::Get()->Equip(this, pLordArmor, nullptr, 1, nullptr, false, true, false, false);

    g_forceAnimation = true;

    BSFixedString str("isLevitating");
    uint32_t isLevitating = GetAnimationVariableInt(&str);
    spdlog::critical("isLevitating {}", isLevitating);

    // By default, a loaded vampire lord is not levitating.
    if (isLevitating)
    {
        BSFixedString levitation("LevitationToggle");
        SendAnimationEvent(&levitation);
    }

    // TODO: weapon draw code does not seem to take care of this
    //BSFixedString weapEquip("WeapEquip");
    //SendAnimationEvent(&weapEquip);

    g_forceAnimation = false;
}

char TP_MAKE_THISCALL(HookSetPosition, Actor, NiPoint3& aPosition)
{
    const auto pExtension = apThis ? apThis->GetExtension() : nullptr;
    const auto bIsRemote = pExtension && pExtension->IsRemote();

    if (bIsRemote && !ScopedReferencesOverride::IsOverriden())
        return 1;

    // Don't interfere with non actor references, or the player, or if we are calling our self
    if (apThis->formType != Actor::Type || apThis == PlayerCharacter::Get() || ScopedReferencesOverride::IsOverriden())
        return TiltedPhoques::ThisCall(RealSetPosition, apThis, aPosition);

    ScopedReferencesOverride recursionGuard;

    // It just works TM
    apThis->SetPosition(aPosition, false);

    return 1;
}

TP_THIS_FUNCTION(TForceState, void, Actor, const NiPoint3&, float, float, TESObjectCELL*, TESWorldSpace*, bool);
static TForceState* RealForceState = nullptr;

void TP_MAKE_THISCALL(HookForceState, Actor, const NiPoint3& acPosition, float aX, float aZ, TESObjectCELL* apCell, TESWorldSpace* apWorldSpace, bool aUnkBool)
{
    /*const auto pNpc = Cast<TESNPC>(apThis->baseForm);
    if (pNpc)
    {
        spdlog::info("For TESNPC: {}, spawn at {} {} {}", pNpc->fullName.value, apPosition->m_x, apPosition->m_y,
                     apPosition->m_z);
    }*/

    // if (apThis != PlayerCharacter::Get())
    //     return;

    return TiltedPhoques::ThisCall(RealForceState, apThis, acPosition, aX, aZ, apCell, apWorldSpace, aUnkBool);
}

TP_THIS_FUNCTION(TSpawnActorInWorld, bool, Actor);
static TSpawnActorInWorld* RealSpawnActorInWorld = nullptr;

// TODO: this isn't SpawnActorInWorld, this is TESObjectREFR::UpdateReference3D()
bool TP_MAKE_THISCALL(HookSpawnActorInWorld, Actor)
{
    const auto* pNpc = Cast<TESNPC>(apThis->baseForm);
    if (pNpc)
    {
        spdlog::info("Spawn Actor: {:X}, and NPC {}", apThis->formID, pNpc->fullName.value);
    }

    if (apThis->formID == 0)
        LogFormIdZeroActor("UpdateReference3D", apThis);

    return TiltedPhoques::ThisCall(RealSpawnActorInWorld, apThis);
}

TP_THIS_FUNCTION(TDamageActor, bool, Actor, float aDamage, Actor* apHitter, bool aKillMove);
static TDamageActor* RealDamageActor = nullptr;

// The engine's HitData, only the parts the remote player hit path touches. Offsets are from SkyrimSE 1.6.1170
// (ctor 43995, HitData::Populate 44001, armor and block step 44014, Actor::ProcessHitData 38586).
namespace HitDataLayout
{
constexpr size_t kSize = 0x98;
constexpr size_t kAggressorHandle = 0x18;
constexpr size_t kTargetHandle = 0x1C;
constexpr size_t kWeapon = 0x30; // TESObjectWEAP*
constexpr size_t kTotalDamage = 0x50;
constexpr size_t kPhysicalDamage = 0x54; // total damage before the target's armor and block
constexpr size_t kSneakAttackBonus = 0x70; // 44016 applies perk entry 0x12 here before setting the sneak flag
constexpr size_t kFlags = 0x80;
constexpr uint32_t kSneakAttack = 1u << 11;
// Flags the armor and block step reads: bash, power attack, left hand.
constexpr uint32_t kSentFlags = (1u << 14) | (1u << 16) | (1u << 17);

template <class T> T& At(void* apHitData, size_t aOffset) noexcept
{
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(apHitData) + aOffset);
}
} // namespace HitDataLayout

TP_THIS_FUNCTION(TProcessHitData, void, Actor, void* apHitData);
static TProcessHitData* RealProcessHitData = nullptr;

// The HitData the game is applying on this thread, for HookDamageActor().
static thread_local void* s_pProcessedHitData = nullptr;

// The local actor whose hit frame the game is handling on this thread, and the targets it hit meanwhile, for the melee
// diagnostics (see HookHitFrameHandle()).
static thread_local Actor* s_pSwingingActor = nullptr;
static thread_local std::vector<uint32_t>* s_pSwingHitTargets = nullptr;

void TP_MAKE_THISCALL(HookProcessHitData, Actor, void* apHitData)
{
    {
        using namespace HitDataLayout;
        Actor* pAggressor = Cast<Actor>(TESObjectREFR::GetByHandle(At<uint32_t>(apHitData, kAggressorHandle)));
        if (s_pSwingingActor && pAggressor == s_pSwingingActor && s_pSwingHitTargets)
            s_pSwingHitTargets->push_back(apThis->formID);
        else if (pAggressor && pAggressor->GetExtension() && pAggressor->GetExtension()->IsLocal())
            DamageDiagnostics::OnMeleeHitOutsideSwing(pAggressor, apThis);
    }

    void* const pPrevious = s_pProcessedHitData;
    s_pProcessedHitData = apHitData;
    TiltedPhoques::ThisCall(RealProcessHitData, apThis, apHitData);
    s_pProcessedHitData = pPrevious;
}

// The game handles an actor's hit frame here, which is where it looks for what a melee swing hits. For the melee
// diagnostics: logs a swing by the local player or an NPC run here that hits nothing with someone in front of it.
TP_THIS_FUNCTION(THitFrameHandle, bool, void, Actor* apActor, const BSFixedString& acTag);
static THitFrameHandle* RealHitFrameHandle = nullptr;

bool TP_MAKE_THISCALL(HookHitFrameHandle, void, Actor* apActor, const BSFixedString& acTag)
{
    ActorExtension* pExtension = apActor ? apActor->GetExtension() : nullptr;
    // A remote copy's swings are only replayed, its owner's client decides what they hit.
    if (!pExtension || pExtension->IsRemote() || s_pSwingingActor)
        return TiltedPhoques::ThisCall(RealHitFrameHandle, apThis, apActor, acTag);

    std::vector<uint32_t> hitTargets;
    s_pSwingingActor = apActor;
    s_pSwingHitTargets = &hitTargets;
    const bool cResult = TiltedPhoques::ThisCall(RealHitFrameHandle, apThis, apActor, acTag);
    s_pSwingingActor = nullptr;
    s_pSwingHitTargets = nullptr;

    DamageDiagnostics::OnMeleeSwing(apActor, hitTargets.data(), hitTargets.size());
    return cResult;
}

// Whether another player's character sees the local player, for PvP sneaking: in range, inside its view cone and
// with a clear line between them. The engine's own check (37768 from the observer) casts its ray with the observer's
// character controller collision group, see 1.7.104 0x1406a2830. A remote player's copy doesn't get the same result
// as a real NPC there, players facing each other while crouched never saw each other. So the cone is computed here
// and the ray is cast from the local player, whose controller is real. A line of sight goes both ways.
static bool IsLocalPlayerInViewOf(Actor* apObserver, Actor* apPlayer) noexcept
{
    if (apPlayer->GetActorValue(ActorValueInfo::kInvisibility) > 0.f)
        return false;

    // The detection worker (37774) only looks for targets within this distance, so a long range sneak shot keeps
    // its bonus, as the sneak meter shows. The flag is whether the observer is outside, like the worker passes it.
    TP_THIS_FUNCTION(TGetMaxDetectionDistance, float, Actor, Actor*, bool);
    POINTER_SKYRIMSE(TGetMaxDetectionDistance, s_getMaxDetectionDistance, 26364);
    const bool cExterior = apObserver->parentCell && !(apObserver->parentCell->cellFlags & 1);
    const float cMaxDistance = TiltedPhoques::ThisCall(s_getMaxDetectionDistance, apObserver, apPlayer, cExterior);
    const float cDx = apPlayer->position.x - apObserver->position.x;
    const float cDy = apPlayer->position.y - apObserver->position.y;
    const float cDz = apPlayer->position.z - apObserver->position.z;
    if (cDx * cDx + cDy * cDy + cDz * cDz >= cMaxDistance * cMaxDistance)
        return false;

    // fDetectionViewCone (190 by default) is the whole cone in degrees, 37768 compares the heading angle to half of it.
    struct FloatSetting
    {
        void* pVtable;
        float Value;
    };
    POINTER_SKYRIMSE(FloatSetting, s_fDetectionViewCone, 370394);
    const float cHalfCone = s_fDetectionViewCone.Get()->Value * 0.5f * (3.14159265f / 180.f);
    const float cFlatDistance = std::sqrt(cDx * cDx + cDy * cDy);
    if (cFlatDistance > 1.f && cHalfCone < 3.14159265f)
    {
        // Skyrim's heading: z rotation 0 faces +y, increasing clockwise.
        const float cForwardX = std::sin(apObserver->rotation.z);
        const float cForwardY = std::cos(apObserver->rotation.z);
        const float cCos = std::clamp((cForwardX * cDx + cForwardY * cDy) / cFlatDistance, -1.f, 1.f);
        if (std::acos(cCos) > cHalfCone)
            return false;
    }

    // With an angle of 2 pi or more 37768 skips its own cone check and only casts the ray.
    TP_THIS_FUNCTION(TCheckSight, int32_t, Actor, Actor*, float);
    POINTER_SKYRIMSE(TCheckSight, s_checkSight, 37768);
    return TiltedPhoques::ThisCall(s_checkSight, apPlayer, apObserver, 7.f) != 0;
}

// TODO: this is flawed, since it does not account for invulnerable actors
bool TP_MAKE_THISCALL(HookDamageActor, Actor, float aDamage, Actor* apHitter, bool aKillMove)
{
    if (apHitter)
        World::Get().GetRunner().Trigger(HitEvent(apHitter->formID, apThis->formID));

    // Before the damage is applied or sent, so every client gets the same amount.
    aDamage *= PartyDamageSystem::GetMultiplier(apHitter, apThis);

    float realDamage = GameplayFormulas::CalculateRealDamage(apThis, aDamage, aKillMove);

    float currentHealth = apThis->GetActorValue(ActorValueInfo::kHealth);
    bool wouldKill = (currentHealth - realDamage) <= 0.f;

    const auto* pExHittee = apThis->GetExtension();

    // Applies the hit here and sends the health change to the others, logged for the damage diagnostics.
    const auto applyHere = [&](const char* acpPath) -> bool
    {
        const uint64_t cHitId = DamageDiagnostics::OnLocalHit(apThis, apHitter, aDamage, realDamage, acpPath);
        World::Get().GetRunner().Trigger(HealthChangeEvent(apThis->formID, -realDamage));
        // Only its owner decides whether an essential or protected NPC goes down or dies, from the health change sent above.
        // Any other NPC's copy takes the killing blow, or it would kneel instead of falling into its ragdoll.
        float damage = aDamage;
        if (wouldKill && !aKillMove && realDamage > 0.f && pExHittee->IsRemote() && !pExHittee->IsPlayer() && apThis->GoesDown())
            damage *= std::max(currentHealth - 1.f, 0.f) / realDamage;
        const bool cResult = TiltedPhoques::ThisCall(RealDamageActor, apThis, damage, apHitter, aKillMove);
        DamageDiagnostics::OnDamageApplied(cHitId, apThis, currentHealth);
        return cResult;
    };

    if (pExHittee->IsLocalPlayer())
    {
        if (apHitter && apHitter->GetExtension()->IsRemote())
        {
            // A weapon hit from a remote player or an NPC owned by another client: its copy here only replays the
            // swing and misses most of the time. The attacker's own client sees the real hit and sends it, it lands
            // through Actor::ApplyHitFromOwner(). That client also applies the PvP setting.
            if (s_pProcessedHitData)
            {
                // ProcessHitData calls this once per hit, anything it triggers after that isn't the weapon hit.
                s_pProcessedHitData = nullptr;
                return false;
            }

            // Spell damage (Blizzard, Ice Spike) comes through here from the effect the attacker's client sent, see
            // MagicTarget::AddTargetData::IsAttackOnPlayer(). It has to land, except from a player without PvP.
            if (!World::Get().GetServerSettings().PvpEnabled && (apHitter->GetExtension()->IsPlayer() || apHitter->IsPlayerSummon()))
                return false;
        }

        return applyHere("hittee-local-player");
    }
    else if (pExHittee->IsRemotePlayer())
    {
        // The local player or an NPC owned here landed a weapon hit on another player. Send the damage from before
        // armor and block to that player's client, which applies its own armor, block, perks and difficulty, like
        // a hit from an enemy, see Actor::ApplyHitFromOwner().
        void* const pHitData = s_pProcessedHitData;
        if (pHitData && apHitter && apHitter->GetExtension()->IsLocal())
        {
            // ProcessHitData calls this once per hit, don't send it again from anything it triggers.
            s_pProcessedHitData = nullptr;

            const bool cFromPlayer = apHitter->GetExtension()->IsPlayer() || apHitter->IsPlayerSummon();
            if (World::Get().GetServerSettings().PvpEnabled || !cFromPlayer)
            {
                using namespace HitDataLayout;
                const auto* pWeapon = At<TESObjectWEAP*>(pHitData, kWeapon);
                float physicalDamage = At<float>(pHitData, kPhysicalDamage);

                // Only correct a bonus that survived the engine's own detection check.
                const float cSneakBonus = At<float>(pHitData, kSneakAttackBonus);
                if ((At<uint32_t>(pHitData, kFlags) & kSneakAttack) && cSneakBonus > 1.f && apHitter->GetExtension()->IsLocalPlayer())
                {
                    if (IsLocalPlayerInViewOf(apThis, apHitter))
                    {
                        spdlog::info("PvP sneak attack on {:X} by {:X} dropped, the victim sees the attacker: {} -> {}", apThis->formID, apHitter->formID,
                                     physicalDamage, physicalDamage / cSneakBonus);
                        physicalDamage /= cSneakBonus;
                    }
                    else
                        spdlog::info("PvP sneak attack on {:X} by {:X} kept (x{}), the attacker is out of the victim's sight", apThis->formID, apHitter->formID, cSneakBonus);
                }

                DamageDiagnostics::OnPlayerHitSent(apThis, apHitter, physicalDamage);
                World::Get().GetRunner().Trigger(PlayerHitEvent{apThis->formID, apHitter->formID, pWeapon ? pWeapon->formID : 0,
                                                                physicalDamage, At<uint32_t>(pHitData, kFlags) & kSentFlags});
            }
        }

        return wouldKill;
    }

    if (apHitter)
    {
        const auto* pExHitter = apHitter->GetExtension();
        if (pExHitter->IsLocalPlayer())
        {
            return applyHere("hitter-local-player");
        }
        if (pExHitter->IsRemotePlayer())
        {
            return wouldKill;
        }
    }

    if (pExHittee->IsLocal())
    {
        return applyHere("hittee-local-npc");
    }
    else
    {
        return wouldKill;
    }
}

void Actor::ApplyHitFromOwner(Actor* apAttacker, TESObjectWEAP* apWeapon, float aPhysicalDamage, uint32_t aHitFlags) noexcept
{
    using namespace HitDataLayout;

    TP_THIS_FUNCTION(THitDataCtor, void*, void);
    TP_THIS_FUNCTION(THitDataDtor, void, void);
    TP_THIS_FUNCTION(TCalcArmorAndBlock, void, void, bool aSkipBlock);
    using TApplyPerkEntryPoint = void(uint32_t aEntry, Actor* apOwner, ...);

    POINTER_SKYRIMSE(THitDataCtor, s_hitDataCtor, 43995);
    POINTER_SKYRIMSE(THitDataDtor, s_hitDataDtor, 43997);
    POINTER_SKYRIMSE(TCalcArmorAndBlock, s_calcArmorAndBlock, 44014);
    POINTER_SKYRIMSE(TApplyPerkEntryPoint, s_applyPerkEntryPoint, 23526);
    constexpr uint32_t kModIncomingDamage = 0x24;

    // Rebuild the hit against this, the real player: the engine's armor and block step reads this actor's own armor
    // rating, skills, block, perks and whatever mods change, which the attacker's copy of the player doesn't have.
    alignas(16) uint8_t hitData[kSize]{};
    TiltedPhoques::ThisCall(s_hitDataCtor, hitData);
    At<uint32_t>(hitData, kAggressorHandle) = apAttacker ? apAttacker->GetHandle().handle.iBits : 0;
    At<uint32_t>(hitData, kTargetHandle) = GetHandle().handle.iBits;
    At<TESObjectWEAP*>(hitData, kWeapon) = apWeapon;
    At<uint32_t>(hitData, kFlags) |= aHitFlags & kSentFlags;
    At<float>(hitData, kTotalDamage) = aPhysicalDamage;

    TiltedPhoques::ThisCall(s_calcArmorAndBlock, hitData, false);

    // The game applies this one before armor, from the target's perks, so the attacker's copy couldn't.
    const float cAfterArmor = At<float>(hitData, kTotalDamage);
    float damage = cAfterArmor;
    if (apAttacker && apWeapon)
        s_applyPerkEntryPoint.Get()(kModIncomingDamage, this, apAttacker, apWeapon, &damage);

    TiltedPhoques::ThisCall(s_hitDataDtor, hitData);

    // The game's own damage applies the difficulty multiplier and handles bleedout and death like for a local hit.
    // Calls the original so the hook doesn't treat it as a new hit, other clients get the health from the sync.
    const float cHealthBefore = GetActorValue(ActorValueInfo::kHealth);
    if (damage > 0.f)
        TiltedPhoques::ThisCall(RealDamageActor, this, damage, apAttacker, false);

    DamageDiagnostics::OnPlayerHitReceived(apAttacker, aPhysicalDamage, cAfterArmor, damage, cHealthBefore, GetActorValue(ActorValueInfo::kHealth));
}

TP_THIS_FUNCTION(TApplyActorEffect, void, ActiveEffect, Actor* apTarget, float aEffectValue, unsigned int unk1);
static TApplyActorEffect* RealApplyActorEffect = nullptr;

void TP_MAKE_THISCALL(HookApplyActorEffect, ActiveEffect, Actor* apTarget, float aEffectValue, unsigned int unk1)
{
    const auto* pValueModEffect = Cast<ValueModifierEffect>(apThis);

    if (pValueModEffect)
    {
        if (pValueModEffect->actorValueIndex == ActorValueInfo::kHealth && aEffectValue > 0.0f)
        {
            if (apTarget && apTarget->GetExtension())
            {
                const auto pExTarget = apTarget->GetExtension();
                if (pExTarget->IsLocal())
                {
                    World::Get().GetRunner().Trigger(HealthChangeEvent(apTarget->formID, aEffectValue));
                    return TiltedPhoques::ThisCall(RealApplyActorEffect, apThis, apTarget, aEffectValue, unk1);
                }
                return;
            }
        }
    }

    return TiltedPhoques::ThisCall(RealApplyActorEffect, apThis, apTarget, aEffectValue, unk1);
}

TP_THIS_FUNCTION(TRegenAttributes, void*, Actor, int aId, float regenValue);
static TRegenAttributes* RealRegenAttributes = nullptr;

void* TP_MAKE_THISCALL(HookRegenAttributes, Actor, int aId, float aRegenValue)
{
    if (aId != ActorValueInfo::kHealth)
    {
        return TiltedPhoques::ThisCall(RealRegenAttributes, apThis, aId, aRegenValue);
    }

    const auto* pExTarget = apThis->GetExtension();
    if (pExTarget->IsRemote())
    {
        return 0;
    }

    World::Get().GetRunner().Trigger(HealthChangeEvent(apThis->formID, aRegenValue));
    return TiltedPhoques::ThisCall(RealRegenAttributes, apThis, aId, aRegenValue);
}

void TP_MAKE_THISCALL(HookAddInventoryItem, Actor, TESBoundObject* apItem, ExtraDataList* apExtraData, int32_t aCount, TESObjectREFR* apOldOwner)
{
    if (!ScopedInventoryOverride::IsOverriden())
    {
        auto& modSystem = World::Get().GetModSystem();

        Inventory::Entry item{};
        modSystem.GetServerModId(apItem->formID, item.BaseId);
        AlchemyItem::Capture(apItem, item);
        item.Count = aCount;

        if (apExtraData)
            apThis->GetItemFromExtraData(item, apExtraData);

        QueueActorInventoryChange(InventoryChangeEvent(apThis->formID, std::move(item)), apOldOwner);
    }

    TiltedPhoques::ThisCall(RealAddInventoryItem, apThis, apItem, apExtraData, aCount, apOldOwner);
}

void* TP_MAKE_THISCALL(HookPickUpObject, Actor, TESObjectREFR* apObject, int32_t aCount, bool aUnk1, float aUnk2)
{
    if (!ScopedInventoryOverride::IsOverriden())
    {
        auto& modSystem = World::Get().GetModSystem();

        Inventory::Entry item{};
        modSystem.GetServerModId(apObject->baseForm->formID, item.BaseId);
        AlchemyItem::Capture(apObject->baseForm, item);
        item.Count = aCount;

        if (apObject->GetExtraDataList())
            apThis->GetItemFromExtraData(item, apObject->GetExtraDataList());

        // This is here so that objects that are picked up on both clients, aka non temps, are synced through activation sync.
        // The inventory change event should always be sent to the server, otherwise the server inventory won't be updated.
        bool shouldUpdateClients = apObject->IsTemporary() && !ScopedActivateOverride::IsOverriden();

        QueueActorInventoryChange(InventoryChangeEvent(apThis->formID, std::move(item), shouldUpdateClients));
    }

    // A dropped item may be server-tracked; the other clients need to delete their copy.
    if (apObject->IsTemporary() && apThis->GetExtension()->IsLocal())
        World::Get().GetRunner().Trigger(ReferencePickUpEvent(apObject->formID));

    return TiltedPhoques::ThisCall(RealPickUpObject, apThis, apObject, aCount, aUnk1, aUnk2);
}

void Actor::PickUpObject(TESObjectREFR* apObject, int32_t aCount, bool aUnk1, float aUnk2) noexcept
{
    TiltedPhoques::ThisCall(RealPickUpObject, this, apObject, aCount, aUnk1, aUnk2);
}

// The engine refuses to disarm essential actors, and every player is essential because of
// SetPlayerRespawnMode. That has to be lifted while the engine looks for the victim's weapon, in the
// three places that do so: the effect's add check, its start and the task that does the actual drop.
static thread_local bool s_allowEssentialDisarm = false;

void* TP_MAKE_THISCALL(HookGetDisarmableWeapon, Actor)
{
    if (!s_allowEssentialDisarm || !apThis->IsEssential())
        return TiltedPhoques::ThisCall(RealGetDisarmableWeapon, apThis);

    apThis->SetEssential(false);
    void* pResult = TiltedPhoques::ThisCall(RealGetDisarmableWeapon, apThis);
    apThis->SetEssential(true);
    return pResult;
}

bool HookDisarmEffectCheck(void** apArgs)
{
    auto* pTarget = static_cast<MagicTarget*>(apArgs[0]);
    Actor* pTargetActor = pTarget ? pTarget->GetTargetAsActor() : nullptr;

    Actor* pCaster = static_cast<Actor*>(apArgs[1]);
    s_allowEssentialDisarm = pTargetActor && pTargetActor->IsPvpDisarmedBy(pCaster);
    const bool cIsPvp = s_allowEssentialDisarm;
    const bool cResult = RealDisarmEffectCheck(apArgs);
    s_allowEssentialDisarm = false;

    // The check passes only if the victim's level is at most the effect's magnitude (after the caster's perks), and
    // the victim needs a drawn weapon in the right hand. A refusal shows no message to either player, so it goes in the log.
    // Offsets of the check's arguments, from the 1.7.104 disassembly: magnitude at 0x10, result at 0x2C (2: too powerful).
    if (cIsPvp)
    {
        const auto* pArgs = reinterpret_cast<const uint8_t*>(apArgs);
        const float cMagnitude = *reinterpret_cast<const float*>(pArgs + 0x10);
        const int32_t cCheckResult = *reinterpret_cast<const int32_t*>(pArgs + 0x2C);
        spdlog::info("[DisarmDiag] check by {:X} on the local player: {}, level {}, magnitude {:.1f}, result {}{}", pCaster ? pCaster->formID : 0,
                     cResult ? "passed" : "refused", pTargetActor->GetLevel(), cMagnitude, cCheckResult,
                     cCheckResult == 2 ? " (level above magnitude)" : "");
    }

    return cResult;
}

void TP_MAKE_THISCALL(HookDisarmEffectStart, ActiveEffect)
{
    Actor* pTargetActor = apThis->pTarget ? apThis->pTarget->GetTargetAsActor() : nullptr;
    Actor* pCaster = Cast<Actor>(TESObjectREFR::GetByHandle(apThis->hCaster));

    s_allowEssentialDisarm = pTargetActor && pTargetActor->IsPvpDisarmedBy(pCaster);
    TiltedPhoques::ThisCall(RealDisarmEffectStart, apThis);
    s_allowEssentialDisarm = false;
}

bool TP_MAKE_THISCALL(HookDisarm, Actor, Actor* apCaster)
{
    s_allowEssentialDisarm = apThis->IsPvpDisarmedBy(apCaster);
    const bool cResult = TiltedPhoques::ThisCall(RealDisarm, apThis, apCaster);
    s_allowEssentialDisarm = false;
    return cResult;
}

// A hazard (the fire on the ground from a wall spell, for example) only affects actors that are hostile to its owner,
// which the local player never is to a remote player since both are in the player faction.
static thread_local Actor* s_pRemoteHazardOwner = nullptr;

bool TP_MAKE_THISCALL(HookIsHostileToActor, Actor, Actor* apTarget)
{
    if (s_pRemoteHazardOwner && s_pRemoteHazardOwner == apTarget && apThis->GetExtension()->IsLocalPlayer())
        return true;

    // Players fighting each other in PvP, and their summons, see PvpHostilitySystem.
    if (PvpHostilitySystem::AreHostile(apThis, apTarget))
        return true;

    return TiltedPhoques::ThisCall(RealIsHostileToActor, apThis, apTarget);
}

uint64_t HookApplyHazardToPlayer(void** apContext, void* apPlayerHandle)
{
    auto* pOwner = static_cast<Actor*>(apContext[0]);
    if (pOwner && pOwner->GetExtension()->IsRemotePlayer() && World::Get().GetServerSettings().PvpEnabled)
        s_pRemoteHazardOwner = pOwner;

    const uint64_t cResult = RealApplyHazardToPlayer(apContext, apPlayerHandle);
    s_pRemoteHazardOwner = nullptr;
    return cResult;
}

// An explosion ignores whoever its owner isn't fighting while the owner is in combat, and a remote player's
// combat group doesn't have the local player in it.
bool TP_MAKE_THISCALL(HookCheckValidTarget, Actor, TESObjectREFR* apTarget)
{
    if (apTarget == PlayerCharacter::Get() && apThis->GetExtension()->IsRemotePlayer() && World::Get().GetServerSettings().PvpEnabled)
        return true;

    return TiltedPhoques::ThisCall(RealCheckValidTarget, apThis, apTarget);
}

void* TP_MAKE_THISCALL(HookDropObject, Actor, void* apResult, TESBoundObject* apObject, ExtraDataList* apExtraData, int32_t aCount, NiPoint3* apLocation, NiPoint3* apRotation)
{
    auto& modSystem = World::Get().GetModSystem();

    Inventory::Entry item{};
    modSystem.GetServerModId(apObject->formID, item.BaseId);
    AlchemyItem::Capture(apObject, item);
    item.Count = -aCount;

    if (apExtraData)
        apThis->GetItemFromExtraData(item, apExtraData);

    // GetItemFromExtraData() overwrites the count with the stack's ExtraCount.
    item.Count = -aCount;

    // Other clients only remove the item from the inventory; DroppedItemService syncs the placed reference.
    QueueActorInventoryChange(InventoryChangeEvent(apThis->formID, item));

    void* pResult = nullptr;
    {
        ScopedInventoryOverride _;
        pResult = TiltedPhoques::ThisCall(RealDropObject, apThis, apResult, apObject, apExtraData, aCount, apLocation, apRotation);
    }

    if (apThis == PlayerCharacter::Get())
    {
        const auto* pHandle = static_cast<BSPointerHandle<TESObjectREFR>*>(apResult);
        if (TESObjectREFR* pDropped = TESObjectREFR::GetByHandle(pHandle->handle.iBits))
        {
            item.Count = aCount;
            World::Get().GetRunner().Trigger(DropItemEvent(pDropped->formID, std::move(item)));
        }
    }

    return pResult;
}

// The detection worker (42742) computes the score, builds a DetectionState (42760) and
// publishes it (42704). Adjust the score before the engine records the last detected
// position and time. Both the sneak meter and sneak attacks use a positive score.
TP_THIS_FUNCTION(TCalculateDetection, void, Actor, Actor*, int32_t*, bool*, bool*, int32_t*, NiPoint3*, void*, void*, void*);
static TCalculateDetection* RealCalculateDetection = nullptr;

void TP_MAKE_THISCALL(HookCalculateDetection, Actor, Actor* apTarget, int32_t* apLevel, bool* apInView, bool* apHasLos,
                      int32_t* apLosResult, NiPoint3* apPosition, void* apUnk8, void* apUnk9, void* apUnk10)
{
    TiltedPhoques::ThisCall(RealCalculateDetection, apThis, apTarget, apLevel, apInView, apHasLos, apLosResult, apPosition, apUnk8, apUnk9, apUnk10);

    // Keep native detection (including sound) in every direction. Players detect each other like NPCs do, it's what
    // sneaking and pickpocketing play against. A player cannot hide in plain sight just by raising their Sneak skill.
    // Party members don't, unless PvP is on, see HookUpdateDetectionState().
    if (*apLevel > 0 || apTarget != PlayerCharacter::Get())
        return;

    const auto* pObserver = apThis->GetExtension();
    if (!pObserver || !pObserver->IsRemotePlayer() || (!World::Get().IsPvpEnabled() && PvpHostilitySystem::IsPartyMemberCopy(apThis)))
        return;

    // The engine's in-view result fails for a remote player's copy, see IsLocalPlayerInViewOf().
    const bool cEngineInView = *apInView;
    const bool cInView = cEngineInView ? apTarget->GetActorValue(ActorValueInfo::kInvisibility) <= 0.f : IsLocalPlayerInViewOf(apThis, apTarget);

    // Until PvP sneaking is confirmed in game: whether this runs for players at all and what each check says.
    static std::atomic<uint64_t> s_lastLogTick{0};
    const uint64_t cNow = GetTickCount64();
    uint64_t lastLog = s_lastLogTick.load(std::memory_order_relaxed);
    if (cNow - lastLog >= 2000 && s_lastLogTick.compare_exchange_strong(lastLog, cNow, std::memory_order_relaxed))
        spdlog::info("[PvpDetect] player copy {:X} looks at the local player: engine level {} in view {}, ours in view {}", apThis->formID, *apLevel, cEngineInView, cInView);

    if (cInView)
    {
        *apInView = true;
        *apLevel = 1;
    }
}

TP_THIS_FUNCTION(TUpdateDetectionState, void, ActorKnowledge, void*);
static TUpdateDetectionState* RealUpdateDetectionState = nullptr;

void TP_MAKE_THISCALL(HookUpdateDetectionState, ActorKnowledge, void* apState)
{
    // With PvP off, party members don't give the local player away: their copies never detect the local player, so
    // they don't open the sneak eye. Other players still do, like NPCs, so a watchful stranger stops a pickpocket.
    // With PvP on everyone detects everyone, party members duel and train on each other.
    if (!World::Get().IsPvpEnabled())
    {
        auto* pTarget = TESObjectREFR::GetByHandle(apThis->hTarget);
        if (pTarget && pTarget == PlayerCharacter::Get())
        {
            auto* pReference = TESObjectREFR::GetByHandle(apThis->hOwner);
            auto* pOwner = pReference ? Cast<Actor>(pReference) : nullptr;
            if (pOwner && PvpHostilitySystem::IsPartyMemberCopy(pOwner))
                return;
        }
    }

    return TiltedPhoques::ThisCall(RealUpdateDetectionState, apThis, apState);
}


struct DialogueItem;

// TODO: This is an AIProcess function
TP_THIS_FUNCTION(TProcessResponse, uint64_t, void, DialogueItem* apVoice, Actor* apTalkingActor, Actor* apTalkedToActor);
static TProcessResponse* RealProcessResponse = nullptr;

uint64_t TP_MAKE_THISCALL(HookProcessResponse, void, DialogueItem* apVoice, Actor* apTalkingActor, Actor* apTalkedToActor)
{
    if (apTalkingActor)
    {
        if (apTalkingActor->GetExtension()->IsRemotePlayer())
            return 0;
    }
    return TiltedPhoques::ThisCall(RealProcessResponse, apThis, apVoice, apTalkingActor, apTalkedToActor);
}

bool TP_MAKE_THISCALL(HookInitiateMountPackage, Actor, Actor* apMount)
{
    // The server tells every client who rides what. Taking over a ridden mount would steal the reins from its rider.
    if (apMount && apThis->GetExtension()->IsLocal() && World::Get().GetCharacterService().IsMountOccupiedByOther(apMount->formID, apThis->formID))
    {
        spdlog::info("Mount {:X} is already ridden, {:X} cannot mount it", apMount->formID, apThis->formID);
        return false;
    }

    if (apMount && apThis->GetExtension()->IsLocal())
        World::Get().GetRunner().Trigger(MountEvent(apThis->formID, apMount->formID));

    return TiltedPhoques::ThisCall(RealInitiateMountPackage, apThis, apMount);
}

TP_THIS_FUNCTION(TEndInteraction, void, RefrInteraction, bool aUnk);
static TEndInteraction* RealEndInteraction = nullptr;

// Every engine path that removes the interaction between a rider and its mount ends here (41539), not only the normal
// dismount (38696), so this is where the rider gets off. The engine clears both handles inside, so they are read first.
void TP_MAKE_THISCALL(HookEndInteraction, RefrInteraction, bool aUnk)
{
    if (const auto* pInteraction = Cast<MountInteraction>(apThis))
    {
        Actor* pRider = Cast<Actor>(TESObjectREFR::GetByHandle(pInteraction->hRider));
        Actor* pMount = Cast<Actor>(TESObjectREFR::GetByHandle(pInteraction->hMount));
        if (pRider && pMount && pRider->GetExtension()->IsLocal())
            World::Get().GetRunner().Trigger(DismountEvent(pRider->formID, pMount->formID));
    }

    TiltedPhoques::ThisCall(RealEndInteraction, apThis, aUnk);
}

TP_THIS_FUNCTION(TUnequipObject, void, Actor, void* apUnk1, TESBoundObject* apObject, int32_t aUnk2, void* apUnk3);
static TUnequipObject* RealUnequipObject = nullptr;

void TP_MAKE_THISCALL(HookUnequipObject, Actor, void* apUnk1, TESBoundObject* apObject, int32_t aUnk2, void* apUnk3)
{
    TiltedPhoques::ThisCall(RealUnequipObject, apThis, apUnk1, apObject, aUnk2, apUnk3);
}

// Returns a float in xmm0, 0 when nothing was played. Callers check it for -1.0 (lip file failed to load).
TP_THIS_FUNCTION(TSpeakSoundFunction, float, Actor, const char* apName, uint32_t* a3, uint32_t a4, uint32_t a5, uint32_t a6, uint64_t a7, uint64_t a8, uint64_t a9, bool a10, uint64_t a11, bool a12, bool a13, bool a14);
static TSpeakSoundFunction* RealSpeakSoundFunction = nullptr;

float TP_MAKE_THISCALL(HookSpeakSoundFunction, Actor, const char* apName, uint32_t* a3, uint32_t a4, uint32_t a5, uint32_t a6, uint64_t a7, uint64_t a8, uint64_t a9, bool a10, uint64_t a11, bool a12, bool a13, bool a14)
{
    spdlog::debug("a3: {:X}, a4: {}, a5: {}, a6: {}, a7: {}, a8: {:X}, a9: {:X}, a10: {}, a11: {:X}, a12: {}, a13: {}, a14: {}", (uint64_t)a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14);

    // The player having the conversation may not own this NPC. Ambient
    // speech still comes only from the actor's simulation owner.
    const bool cIsPlayerDialogue = MenuTopicManager::IsPlayerDialogueSpeaker(apThis);
    const bool cShouldSync = apThis->GetExtension()->IsLocal() || cIsPlayerDialogue;

    // Lines from a scene let other clients that play the same scene skip them, unless their copy is stuck in an earlier
    // phase. Menu dialogue always plays.
    BGSScene* pScene = cIsPlayerDialogue ? nullptr : apThis->GetCurrentScene();
    uint32_t sceneId = 0;
    uint32_t scenePhase = 0;
    if (pScene && pScene->isPlaying)
    {
        sceneId = pScene->formID;
        scenePhase = pScene->currentPhaseIndex;
    }

    if (cShouldSync)
        World::Get().GetRunner().Trigger(DialogueEvent(apThis->formID, apName, sceneId, scenePhase));

    return TiltedPhoques::ThisCall(RealSpeakSoundFunction, apThis, apName, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14);
}

void Actor::SpeakSound(const char* pFile)
{
    uint32_t handle[3]{};
    handle[0] = -1;
    TiltedPhoques::ThisCall(RealSpeakSoundFunction, this, pFile, handle, 0, 0x32, 0, 0, 0, 0, 0, 0, 0, 1, 1);
}

char TP_MAKE_THISCALL(HookActorProcess, Actor, float aDeltaTime)
{
    // Suppress local movement for remote actors, but preserve controller timing. A dead NPC still needs its update,
    // that's where the game takes it from its dying pose into its ragdoll. Without it, the body stays kneeling or on
    // its feet.
    if (apThis->GetExtension()->IsRemote() && (apThis->GetExtension()->IsPlayer() || !apThis->IsDead()))
    {
        if (apThis->currentProcess)
        {
            if (auto* pController = apThis->currentProcess->GetCharController())
                pController->UpdateStepTiming(aDeltaTime);
        }
        return 0;
    }

    return TiltedPhoques::ThisCall(RealActorProcess, apThis, aDeltaTime);
}

TP_THIS_FUNCTION(TProcessTracking, void, Actor, float aDelta);
static TProcessTracking* RealProcessTracking = nullptr;

void TP_MAKE_THISCALL(HookProcessTracking, Actor, float aDelta)
{
    // See InterpolationSystem's `lookAt` logic
    if (apThis->GetExtension()->IsRemotePlayer())
        return;

    TiltedPhoques::ThisCall(RealProcessTracking, apThis, aDelta);
}

TP_THIS_FUNCTION(TAddDeathItems, void, Actor);
static TAddDeathItems* RealAddDeathItems = nullptr;

void TP_MAKE_THISCALL(HookAddDeathItems, Actor)
{
    if (apThis->GetExtension()->IsRemote())
        return;

    // The game only skips reanimated corpses. A summon vanishes when it dies, so its death items (a flame atronach's
    // fire salts) would only be synced to the server and the other players for a body nobody can loot.
    if (apThis->IsCommandedActor())
        return;

    TiltedPhoques::ThisCall(RealAddDeathItems, apThis);
}

TP_THIS_FUNCTION(TIsFleeing, bool, Actor);
static TIsFleeing* RealIsFleeing = nullptr;

bool TP_MAKE_THISCALL(HookIsFleeing, Actor)
{
    // TODO: Player or RemotePlayer? Can players be in fleeing mode in skyrim?
    // TODO: investigate why the flee flag is set at all on remote players sometimes.
    if (apThis->GetExtension()->IsPlayer())
        return false;
    
    return TiltedPhoques::ThisCall(RealIsFleeing, apThis);
}

struct TESTopicInfo;

// Actor's override of TESObjectREFR::SetDialogueWithPlayer, vtable slot 0x41. Every conversation with the local
// player starts here: the player talking to an NPC (TESNPC::Activate) passes aForceGreet = false, an NPC starting one
// (force-greet packages, scripted activations, queued greets) passes true. aStart = false ends a conversation.
TP_THIS_FUNCTION(TSetDialogueWithPlayer, bool, Actor, bool aStart, bool aForceGreet, TESTopicInfo* apTopic);
static TSetDialogueWithPlayer* RealSetDialogueWithPlayer = nullptr;

bool TP_MAKE_THISCALL(HookSetDialogueWithPlayer, Actor, bool aStart, bool aForceGreet, TESTopicInfo* apTopic)
{
    // Never stand in the way of a conversation ending.
    if (aStart)
    {
        auto& dialogueService = World::Get().GetDialogueService();
        const auto cVerdict = dialogueService.CheckConversationStart(apThis, aForceGreet);
        if (cVerdict != DialogueService::ConversationVerdict::kAllow)
        {
            // The game refuses like this itself when the player can't talk: the caller keeps its greet and tries
            // again later.
            dialogueService.OnConversationRefused(apThis, cVerdict);
            return false;
        }
    }

    const bool cResult = TiltedPhoques::ThisCall(RealSetDialogueWithPlayer, apThis, aStart, aForceGreet, apTopic);
    if (aStart && cResult)
        World::Get().ctx().at<CutsceneService>().OnConversationStart(aForceGreet ? apThis->formID : 0);
    return cResult;
}

// Papyrus Actor.SetOutfit. The old outfit's items leave through RemoveItem and the new ones are equipped, both synced,
// but the new items are added inside InventoryChanges (InitInventoryIfRequired -> InitOutfitItems), past the add hooks.
using TSetOutfit = void(void* apVm, uint32_t aStackId, Actor* apActor, TESForm* apOutfit, bool aSleepOutfit);
static TSetOutfit* RealSetOutfit = nullptr;

// The game marks the items an outfit gave (ExtraOutfitItem) and SetOutfit removes only those. An inventory set from the
// network has no marks, so the old outfit would stay, and its armor could win over the new one.
static void RemoveUnmarkedOutfitItems(Actor* apActor, const BGSOutfit* apOutfit) noexcept
{
    const auto* pChanges = apActor->GetContainerChanges();
    if (!pChanges || !pChanges->entries)
        return;

    // Removing changes the lists, so collect first.
    Vector<std::pair<TESBoundObject*, ExtraDataList*>> leftovers;
    for (auto* pEntry : *pChanges->entries)
    {
        if (!pEntry || !pEntry->form)
            continue;

        bool isOutfitItem = false;
        for (const auto* pItem : apOutfit->outfitItems)
            isOutfitItem |= pItem == pEntry->form;
        if (!isOutfitItem)
            continue;

        int32_t unmarked = pEntry->count;
        ExtraDataList* pUnmarkedList = nullptr;
        if (pEntry->dataList)
        {
            for (auto* pList : *pEntry->dataList)
            {
                if (!pList)
                    continue;

                if (pList->Contains(ExtraDataType::OutfitItem))
                {
                    const auto* pCount = Cast<ExtraCount>(pList->GetByType(ExtraDataType::Count));
                    unmarked -= pCount ? pCount->count : 1;
                }
                else if (!pUnmarkedList || pList->Contains(ExtraDataType::Worn))
                    pUnmarkedList = pList;
            }
        }

        auto* pObject = Cast<TESBoundObject>(pEntry->form);
        if (pObject && unmarked > 0)
            leftovers.push_back({pObject, pUnmarkedList});
    }

    for (const auto& [pObject, pList] : leftovers)
    {
        spdlog::info("Removing {:X} of the old outfit from actor {:X}", pObject->formID, apActor->formID);
        apActor->RemoveItem(pObject, 1, ITEM_REMOVE_REASON::kRemove, pList, nullptr);
    }
}

void HookSetOutfit(void* apVm, uint32_t aStackId, Actor* apActor, TESForm* apOutfit, bool aSleepOutfit)
{
    if (apActor && apOutfit && !aSleepOutfit && apActor != PlayerCharacter::Get())
    {
        const auto* pBase = Cast<TESNPC>(apActor->baseForm);
        if (pBase && pBase->defaultOutfit && pBase->defaultOutfit != apOutfit)
            RemoveUnmarkedOutfitItems(apActor, pBase->defaultOutfit);
    }

    RealSetOutfit(apVm, aStackId, apActor, apOutfit, aSleepOutfit);

    if (apActor && apOutfit)
        World::Get().GetRunner().Trigger(OutfitChangeEvent(apActor->formID));
}

void Actor::StartDialogueWithPlayer() noexcept
{
    TiltedPhoques::ThisCall(RealSetDialogueWithPlayer, this, true, false, nullptr);
}

static TiltedPhoques::Initializer s_actorHooks(
    []()
    {
        POINTER_SKYRIMSE(TActorProcess, s_actorProcess, 37356);
        POINTER_SKYRIMSE(TSetPosition, s_setPosition, 19790);
        POINTER_SKYRIMSE(TRemoveSpell, s_removeSpell, 38717);
        POINTER_SKYRIMSE(TCharacterConstructor, s_characterCtor, 40245);
        POINTER_SKYRIMSE(TCharacterConstructor2, s_characterCtor2, 40246);
        POINTER_SKYRIMSE(TCharacterDestructor, s_characterDtor, 37175);
        POINTER_SKYRIMSE(TGetLocation, s_GetActorLocation, 19812);
        POINTER_SKYRIMSE(TForceState, s_ForceState, 37313);
        POINTER_SKYRIMSE(TSpawnActorInWorld, s_SpawnActorInWorld, 19742);
        POINTER_SKYRIMSE(TDamageActor, s_damageActor, 37335);
        POINTER_SKYRIMSE(TProcessHitData, s_processHitData, 38586);
        POINTER_SKYRIMSE(TApplyActorEffect, s_applyActorEffect, 35086);
        POINTER_SKYRIMSE(TRegenAttributes, s_regenAttributes, 37448);
        POINTER_SKYRIMSE(TAddInventoryItem, s_addInventoryItem, 37525);
        POINTER_SKYRIMSE(TPickUpObject, s_pickUpObject, 37521);
        POINTER_SKYRIMSE(TDropObject, s_dropObject, 40454);
        POINTER_SKYRIMSE(TGetDisarmableWeapon, s_getDisarmableWeapon, 37523);
        POINTER_SKYRIMSE(TDisarm, s_disarm, 37524);
        POINTER_SKYRIMSE(TDisarmEffectStart, s_disarmEffectStart, 34286);
        POINTER_SKYRIMSE(TDisarmEffectCheck, s_disarmEffectCheck, 34289);
        POINTER_SKYRIMSE(TIsHostileToActor, s_isHostileToActor, 37537);
        POINTER_SKYRIMSE(TCheckValidTarget, s_checkValidTarget, 38560);
        POINTER_SKYRIMSE(TApplyHazardToPlayer, s_applyHazardToPlayer, 43987);
        POINTER_SKYRIMSE(TCalculateDetection, s_calculateDetection, 37774);
        POINTER_SKYRIMSE(TUpdateDetectionState, s_updateDetectionState, 42704);
        POINTER_SKYRIMSE(TProcessResponse, s_processResponse, 39643);
        POINTER_SKYRIMSE(TInitiateMountPackage, s_initiateMountPackage, 37905);
        POINTER_SKYRIMSE(TEndInteraction, s_endInteraction, 41539);
        POINTER_SKYRIMSE(TUnequipObject, s_unequipObject, 37975);
        POINTER_SKYRIMSE(TSpeakSoundFunction, s_speakSoundFunction, 37542);
        POINTER_SKYRIMSE(TAddDeathItems, addDeathItems, 37198);
        POINTER_SKYRIMSE(TIsFleeing, isFleeing, 37577);
        POINTER_SKYRIMSE(TSetDialogueWithPlayer, s_setDialogueWithPlayer, 37200);
        POINTER_SKYRIMSE(TSetOutfit, s_setOutfit, 54755);
        POINTER_SKYRIMSE(TUpdateEssentialFlags, s_updateEssentialFlags, 37227);
        POINTER_SKYRIMSE(TProcessTracking, s_processTracking, 38009);

        RealActorProcess = s_actorProcess.Get();
        RealSetPosition = s_setPosition.Get();
        RealRemoveSpell = s_removeSpell.Get();
        FUNC_GetActorLocation = s_GetActorLocation.Get();
        RealCharacterConstructor = s_characterCtor.Get();
        RealCharacterConstructor2 = s_characterCtor2.Get();
        RealForceState = s_ForceState.Get();
        RealSpawnActorInWorld = s_SpawnActorInWorld.Get();
        RealDamageActor = s_damageActor.Get();
        RealProcessHitData = s_processHitData.Get();

        // HitFrameHandler::Handle, the second entry of its vtable.
        POINTER_SKYRIMSE(void*, s_hitFrameHandlerVtbl, 208845);
        RealHitFrameHandle = reinterpret_cast<THitFrameHandle*>(reinterpret_cast<void**>(s_hitFrameHandlerVtbl.Get())[1]);
        RealApplyActorEffect = s_applyActorEffect.Get();
        RealRegenAttributes = s_regenAttributes.Get();
        RealAddInventoryItem = s_addInventoryItem.Get();
        RealPickUpObject = s_pickUpObject.Get();
        RealDropObject = s_dropObject.Get();
        RealGetDisarmableWeapon = s_getDisarmableWeapon.Get();
        RealDisarm = s_disarm.Get();
        RealDisarmEffectStart = s_disarmEffectStart.Get();
        RealDisarmEffectCheck = s_disarmEffectCheck.Get();
        RealIsHostileToActor = s_isHostileToActor.Get();
        RealCheckValidTarget = s_checkValidTarget.Get();
        RealApplyHazardToPlayer = s_applyHazardToPlayer.Get();
        RealCalculateDetection = s_calculateDetection.Get();
        RealUpdateDetectionState = s_updateDetectionState.Get();
        RealProcessResponse = s_processResponse.Get();
        RealInitiateMountPackage = s_initiateMountPackage.Get();
        RealEndInteraction = s_endInteraction.Get();
        RealUnequipObject = s_unequipObject.Get();
        RealSpeakSoundFunction = s_speakSoundFunction.Get();
        RealAddDeathItems = addDeathItems.Get();
        RealIsFleeing = isFleeing.Get();
        RealSetDialogueWithPlayer = s_setDialogueWithPlayer.Get();
        RealSetOutfit = s_setOutfit.Get();
        RealUpdateEssentialFlags = s_updateEssentialFlags.Get();
        RealProcessTracking = s_processTracking.Get();

        TP_HOOK(&RealActorProcess, HookActorProcess);
        TP_HOOK(&RealProcessTracking, HookProcessTracking);
        TP_HOOK(&RealSetPosition, HookSetPosition);
        TP_HOOK(&RealRemoveSpell, HookRemoveSpell);
        TP_HOOK(&RealCharacterConstructor, HookCharacterConstructor);
        TP_HOOK(&RealCharacterConstructor2, HookCharacterConstructor2);
        TP_HOOK(&RealForceState, HookForceState);
        TP_HOOK(&RealSpawnActorInWorld, HookSpawnActorInWorld);
        TP_HOOK(&RealDamageActor, HookDamageActor);
        TP_HOOK(&RealProcessHitData, HookProcessHitData);
        TP_HOOK(&RealHitFrameHandle, HookHitFrameHandle);
        TP_HOOK(&RealApplyActorEffect, HookApplyActorEffect);
        TP_HOOK(&RealRegenAttributes, HookRegenAttributes);
        TP_HOOK(&RealAddInventoryItem, HookAddInventoryItem);
        TP_HOOK(&RealPickUpObject, HookPickUpObject);
        TP_HOOK(&RealDropObject, HookDropObject);
        TP_HOOK(&RealGetDisarmableWeapon, HookGetDisarmableWeapon);
        TP_HOOK(&RealDisarm, HookDisarm);
        TP_HOOK(&RealDisarmEffectStart, HookDisarmEffectStart);
        TP_HOOK(&RealDisarmEffectCheck, HookDisarmEffectCheck);
        TP_HOOK(&RealIsHostileToActor, HookIsHostileToActor);
        TP_HOOK(&RealCheckValidTarget, HookCheckValidTarget);
        TP_HOOK(&RealApplyHazardToPlayer, HookApplyHazardToPlayer);
        TP_HOOK(&RealCalculateDetection, HookCalculateDetection);
        TP_HOOK(&RealUpdateDetectionState, HookUpdateDetectionState);
        TP_HOOK(&RealProcessResponse, HookProcessResponse);
        TP_HOOK(&RealInitiateMountPackage, HookInitiateMountPackage);
        TP_HOOK(&RealEndInteraction, HookEndInteraction);
        TP_HOOK(&RealUnequipObject, HookUnequipObject);
        TP_HOOK(&RealSpeakSoundFunction, HookSpeakSoundFunction);
        TP_HOOK(&RealAddDeathItems, HookAddDeathItems);
        TP_HOOK(&RealIsFleeing, HookIsFleeing);
        TP_HOOK(&RealSetDialogueWithPlayer, HookSetDialogueWithPlayer);
        TP_HOOK(&RealSetOutfit, HookSetOutfit);
        TP_HOOK(&RealUpdateEssentialFlags, HookUpdateEssentialFlags);
    });
