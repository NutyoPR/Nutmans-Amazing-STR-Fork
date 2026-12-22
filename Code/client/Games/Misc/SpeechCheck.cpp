#include <PlayerCharacter.h>
#include <Forms/ActorValueInfo.h>
#include <Services/PartyDialogueService.h>
#include <World.h>

// Speech checks in dialogue are conditions on the player's Speechcraft through GetActorValue: Skyrim.esm runs them on
// the dialogue target (93 conditions, mostly against the SpeechEasy/Average/Hard globals), Enderal on PlayerRef (26 in
// its own Skyrim.esm and 30 in Forgotten Stories, against constants; Enderal's Rhetoric is the Speechcraft actor value). The game evaluates them through
// GetActorValue's condition function, so this one hook covers both.
//
// Confirmed in the 1.7.104 executable with Ghidra: the script function table entry for GetActorValue (opcode 0x100E,
// 361213) holds its condition function at +0x40, 1403308c0 (21416): bool(TESObjectREFR* ref, uint32 actorValue,
// void* unused, double* result). For a Character it stores the value from the ActorValueOwner at +0xB8 and returns
// true. The ID resolves in the 1.6.1170 Address Library too; the function wasn't compared there.
namespace
{
using TGetActorValueCondition = bool(TESObjectREFR* apReference, uint32_t aActorValue, void* apUnused, double* apResult);

TGetActorValueCondition* RealGetActorValueCondition = nullptr;

bool HookGetActorValueCondition(TESObjectREFR* apReference, uint32_t aActorValue, void* apUnused, double* apResult)
{
    const bool cResult = RealGetActorValueCondition(apReference, aActorValue, apUnused, apResult);

    // Only a value the game actually produced: on false the result wasn't written.
    if (cResult && aActorValue == ActorValueInfo::kSpeechcraft && apResult && apReference && apReference == PlayerCharacter::Get())
        World::Get().GetPartyDialogueService().GetLeader().AdjustSpeechCheck(*apResult);

    return cResult;
}
} // namespace

static TiltedPhoques::Initializer s_speechCheckInit(
    []()
    {
        POINTER_SKYRIMSE(TGetActorValueCondition, s_getActorValueCondition, 21416);

        RealGetActorValueCondition = s_getActorValueCondition.Get();

        TP_HOOK(&RealGetActorValueCondition, HookGetActorValueCondition);
    });
