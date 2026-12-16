#include <Misc/BSScript.h>
#include <Misc/NativeFunction.h>

#include <World.h>
#include <Events/PapyrusFunctionRegisterEvent.h>
#include <Forms/TESForm.h>
#include <Misc/GameVM.h>
#include <Actor.h>
#include <PlayerCharacter.h>
#include <Games/ActorExtension.h>
#include <Games/PapyrusFunctions.h>
#include <Games/References.h>
#include <Misc/BSFixedString.h>
#include <Events/ScriptAnimationEvent.h>
#include <BSAnimationGraphManager.h>

#include <cstring>

TP_THIS_FUNCTION(TRegisterPapyrusFunction, void, BSScript::IVirtualMachine, NativeFunction*);
TP_THIS_FUNCTION(TBindEverythingToScript, void, BSScript::IVirtualMachine*);
TP_THIS_FUNCTION(TSignaturesMatch, bool, BSScript::NativeFunction, BSScript::NativeFunction*);
TP_THIS_FUNCTION(TCompareVariables, int64_t, void, BSScript::Variable*, BSScript::Variable*);

TRegisterPapyrusFunction* RealRegisterPapyrusFunction = nullptr;
// The game's VirtualMachine::BindNativeMethod (104788) before our detour, to tell the game's VM from a replacement.
static void* s_pGameBindNativeMethod = nullptr;
TBindEverythingToScript* RealBindEverythingToScript = nullptr;
TSignaturesMatch* RealSignaturesMatch = nullptr;
TCompareVariables* RealCompareVariables = nullptr;

// Papyrus global native: Debug.SendAnimationEvent(ObjectReference arRef, string asEventName).
// ABI matches the repo's PapyrusFunction<> convention: (VM*, stackId, this/tag, args...).
using TDebugSendAnimationEvent = void(BSScript::IVirtualMachine*, uint32_t, void*, TESObjectREFR*, BSFixedString*);
static TDebugSendAnimationEvent* RealDebugSendAnimationEvent = nullptr;

static void HookDebugSendAnimationEvent(BSScript::IVirtualMachine* apVm, uint32_t aStackId, void* apTag, TESObjectREFR* apRef, BSFixedString* apEventName)
{
    const char* pcEventName = apEventName ? apEventName->AsAscii() : nullptr;
    if (apRef && pcEventName && pcEventName[0] != '\0')
    {
        spdlog::debug("Debug.SendAnimationEvent captured: ref {:X}, event {}", apRef->formID, pcEventName);
        World::Get().GetRunner().Trigger(ScriptAnimationEvent(apRef->formID, String{}, pcEventName));
    }

    RealDebugSendAnimationEvent(apVm, aStackId, apTag, apRef, apEventName);
}

// Papyrus native: Actor.PlaySubGraphAnimation(string asEventName). It reaches the graphs of what the actor
// wears, such as a skin armor that fades itself in (Weredragon), which the actor's own animation sync doesn't cover.
using TPlaySubGraphAnimation = void(BSScript::IVirtualMachine*, uint32_t, TESObjectREFR*, BSFixedString*);
static TPlaySubGraphAnimation* RealPlaySubGraphAnimation = nullptr;

static void HookPlaySubGraphAnimation(BSScript::IVirtualMachine* apVm, uint32_t aStackId, TESObjectREFR* apRef, BSFixedString* apEventName)
{
    const char* pcEventName = apEventName ? apEventName->AsAscii() : nullptr;
    Actor* pActor = Cast<Actor>(apRef);
    // Remote copies replay what their owner sends, so only the owner's call is sent.
    if (pActor && pActor->GetExtension()->IsLocal() && pcEventName && pcEventName[0] != '\0')
    {
        spdlog::info("Sending subgraph event {} of {:X} to the other players", pcEventName, apRef->formID);
        World::Get().GetRunner().Trigger(ScriptAnimationEvent(apRef->formID, String{}, pcEventName, true));
    }

    RealPlaySubGraphAnimation(apVm, aStackId, apRef, apEventName);
}

bool SendSubGraphEventUnsynced(TESObjectREFR* apRef, const char* acpEventName) noexcept
{
    if (!apRef || !acpEventName)
        return false;

    const auto spManager = apRef->animationGraphHolder.GetAnimationGraphManagerPtr();
    if (!spManager)
        return false;

    // 63372 is what the PlaySubGraphAnimation native calls with the actor's graph manager. It sends the event to the
    // graphs of what the actor wears and returns whether one of them handled it. It takes the manager's lock itself.
    using TSendEventToSubGraphs = bool(BSAnimationGraphManager*, const BSFixedString*);
    POINTER_SKYRIMSE(TSendEventToSubGraphs, s_sendEventToSubGraphs, 63372);

    const BSFixedString cEventName(acpEventName);
    return s_sendEventToSubGraphs.Get()(spManager.get(), &cEventName);
}

// Records a native as the VM binds it: PapyrusService looks natives up by name, and two of them get hooked here.
static void RecordPapyrusFunction(NativeFunction* apFunction) noexcept
{
    auto& runner = World::Get().GetRunner();

    PapyrusFunctionRegisterEvent event(apFunction->functionName.AsAscii(), apFunction->typeName.AsAscii(), apFunction->functionAddress);

    runner.Trigger(std::move(event));

    if (!RealDebugSendAnimationEvent && apFunction->functionAddress && !strcmp(apFunction->typeName.AsAscii(), "Debug") && !strcmp(apFunction->functionName.AsAscii(), "SendAnimationEvent"))
    {
        RealDebugSendAnimationEvent = reinterpret_cast<TDebugSendAnimationEvent*>(apFunction->functionAddress);
        TP_HOOK_IMMEDIATE(&RealDebugSendAnimationEvent, HookDebugSendAnimationEvent);
        spdlog::info("Hooked Debug.SendAnimationEvent at {}", apFunction->functionAddress);
    }

    if (!RealPlaySubGraphAnimation && apFunction->functionAddress && !strcmp(apFunction->typeName.AsAscii(), "Actor") && !strcmp(apFunction->functionName.AsAscii(), "PlaySubGraphAnimation"))
    {
        RealPlaySubGraphAnimation = reinterpret_cast<TPlaySubGraphAnimation*>(apFunction->functionAddress);
        TP_HOOK_IMMEDIATE(&RealPlaySubGraphAnimation, HookPlaySubGraphAnimation);
        spdlog::info("Hooked Actor.PlaySubGraphAnimation at {}", apFunction->functionAddress);
    }
}

void TP_MAKE_THISCALL(HookRegisterPapyrusFunction, BSScript::IVirtualMachine, NativeFunction* apFunction)
{
    RecordPapyrusFunction(apFunction);

    TiltedPhoques::ThisCall(RealRegisterPapyrusFunction, apThis, apFunction);
}

// Open Papyrus replaces the game's VirtualMachine with its own, so the detour on the game's BindNativeMethod never
// runs and no native gets recorded. Its VM keeps the IVirtualMachine interface and is in place before the game binds
// its natives, so we take over BindNativeMethod in the replacement's vtable instead.
TP_THIS_FUNCTION(TReplacedBindNativeMethod, bool, BSScript::IVirtualMachine, NativeFunction*);
static TReplacedBindNativeMethod* RealReplacedBindNativeMethod = nullptr;

static bool TP_MAKE_THISCALL(HookReplacedBindNativeMethod, BSScript::IVirtualMachine, NativeFunction* apFunction)
{
    RecordPapyrusFunction(apFunction);

    return TiltedPhoques::ThisCall(RealReplacedBindNativeMethod, apThis, apFunction);
}

static void RecordNativesOfReplacedVM(BSScript::IVirtualMachine* apVm) noexcept
{
    // Vtable index (byte offset 0xC0), as in IVirtualMachine.
    constexpr size_t kBindNativeMethodSlot = 0x18;

    if (!apVm || RealReplacedBindNativeMethod)
        return;

    void** pSlot = &(*reinterpret_cast<void***>(apVm))[kBindNativeMethodSlot];
    if (*pSlot == s_pGameBindNativeMethod || *pSlot == reinterpret_cast<void*>(&HookReplacedBindNativeMethod))
        return;

    // Name the module the replacement comes from, for logs: the file name only, as the full path often holds the
    // Windows user name and players share these logs.
    char modulePath[MAX_PATH] = "unknown module";
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(*pSlot), &module))
        GetModuleFileNameA(module, modulePath, MAX_PATH);
    const char* pSeparator = strrchr(modulePath, '\\');
    const char* moduleName = pSeparator ? pSeparator + 1 : modulePath;

    DWORD oldProtect = 0;
    if (!VirtualProtect(pSlot, sizeof(void*), PAGE_READWRITE, &oldProtect))
    {
        spdlog::error("Papyrus: the script VM comes from {} and its BindNativeMethod can't be hooked; natives won't be recorded", moduleName);
        return;
    }

    // The original first, then the hook in one atomic store with a full barrier: Open Papyrus' worker threads may
    // already call through this vtable, and must never reach the hook before it knows where to forward.
    RealReplacedBindNativeMethod = reinterpret_cast<TReplacedBindNativeMethod*>(*pSlot);
    InterlockedExchangePointer(pSlot, reinterpret_cast<void*>(&HookReplacedBindNativeMethod));
    VirtualProtect(pSlot, sizeof(void*), oldProtect, &oldProtect);

    spdlog::info("Papyrus: the script VM comes from {}, recording natives through its BindNativeMethod", moduleName);
}

void TP_MAKE_THISCALL(HookBindEverythingToScript, BSScript::IVirtualMachine*)
{
    RecordNativesOfReplacedVM(*apThis);

    (*apThis)->BindNativeMethod(new BSScript::IsRemotePlayerFunc("IsRemotePlayer", "SkyrimTogetherUtils", PapyrusFunctions::IsRemotePlayer, BSScript::Variable::kBoolean));
    (*apThis)->BindNativeMethod(new BSScript::IsPlayerFunc("IsPlayer", "SkyrimTogetherUtils", PapyrusFunctions::IsPlayer, BSScript::Variable::kBoolean));
    (*apThis)->BindNativeMethod(new BSScript::DidLaunchSkyrimTogetherFunc("DidLaunchSkyrimTogether", "SkyrimTogetherVerifyLaunchScript", PapyrusFunctions::DidLaunchSkyrimTogether, BSScript::Variable::kBoolean));

    TiltedPhoques::ThisCall(RealBindEverythingToScript, apThis);
}

bool TP_MAKE_THISCALL(HookSignaturesMatch, BSScript::NativeFunction, BSScript::NativeFunction* apOther)
{
    /*
    if (!strcmp(apThis->GetName().AsAscii(), "IsRemotePlayer"))
        DebugBreak();
    */

    return TiltedPhoques::ThisCall(RealSignaturesMatch, apThis, apOther);
}

// This is a neat hack, but it has been disabled since it messes up other things like beastform.
// These kinds of issues should be solved with custom scripts now that we have SkyrimTogether.esp anyway.
int64_t TP_MAKE_THISCALL(HookCompareVariables, void, BSScript::Variable* apVar1, BSScript::Variable* apVar2)
{
    BSScript::Object* pObject1 = apVar1->GetObject();
    BSScript::Object* pObject2 = apVar2->GetObject();

    if (!pObject1 || !pObject2)
        return TiltedPhoques::ThisCall(RealCompareVariables, apThis, apVar1, apVar2);

    uint64_t handle1 = pObject1->GetHandle();
    uint64_t handle2 = pObject2->GetHandle();

    auto* pPolicy = GameVM::Get()->virtualMachine->GetObjectHandlePolicy();

    if (!pPolicy || !handle1 || !handle2 || !pPolicy->HandleIsType((uint32_t)Actor::Type, handle1) || !pPolicy->HandleIsType((uint32_t)Actor::Type, handle2) || !pPolicy->IsHandleObjectAvailable(handle1) || !pPolicy->IsHandleObjectAvailable(handle2))
    {
        return TiltedPhoques::ThisCall(RealCompareVariables, apThis, apVar1, apVar2);
    }

    Actor* pActor1 = pPolicy->GetObjectForHandle<Actor>(handle1);
    Actor* pActor2 = pPolicy->GetObjectForHandle<Actor>(handle2);

    if (!pActor1 || !pActor2)
        return TiltedPhoques::ThisCall(RealCompareVariables, apThis, apVar1, apVar2);

    if (pActor1 == PlayerCharacter::Get())
    {
        auto* pExtension = pActor2->GetExtension();
        if (pExtension && pExtension->IsPlayer())
            return 0;
    }
    else if (pActor2 == PlayerCharacter::Get())
    {
        auto* pExtension = pActor1->GetExtension();
        if (pExtension && pExtension->IsPlayer())
            return 0;
    }

    return TiltedPhoques::ThisCall(RealCompareVariables, apThis, apVar1, apVar2);
}

static TiltedPhoques::Initializer s_vmHooks(
    []()
    {
        POINTER_SKYRIMSE(TRegisterPapyrusFunction, s_registerPapyrusFunction, 104788);
        POINTER_SKYRIMSE(TBindEverythingToScript, s_bindEverythingToScript, 55739);
        POINTER_SKYRIMSE(TSignaturesMatch, s_signaturesMatch, 104359);

        // POINTER_SKYRIMSE(TCompareVariables, s_compareVariables, 105220);

        RealRegisterPapyrusFunction = s_registerPapyrusFunction.Get();
        // Before TP_HOOK below turns RealRegisterPapyrusFunction into the trampoline.
        s_pGameBindNativeMethod = reinterpret_cast<void*>(RealRegisterPapyrusFunction);
        RealBindEverythingToScript = s_bindEverythingToScript.Get();
        RealSignaturesMatch = s_signaturesMatch.Get();
        // RealCompareVariables = s_compareVariables.Get();

        TP_HOOK(&RealRegisterPapyrusFunction, HookRegisterPapyrusFunction);
        TP_HOOK(&RealBindEverythingToScript, HookBindEverythingToScript);
        TP_HOOK(&RealSignaturesMatch, HookSignaturesMatch);
        // TP_HOOK(&RealCompareVariables, HookCompareVariables);
    });
