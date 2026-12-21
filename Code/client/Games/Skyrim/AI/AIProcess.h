#pragma once

struct TESForm;
struct MiddleProcess;
struct TESAmmo;
struct bhkCharacterController;
struct HighProcessData;

struct AIProcess
{
    bhkCharacterController* GetCharController() noexcept;
    bool SetCurrentAmmo(TESAmmo* apAmmo) noexcept;

    void KnockExplosion(Actor* apActor, const NiPoint3* aSourceLocation, float afMagnitude);
    void SetHeadTrackTarget(Actor* apOwner, const NiPoint3& acTarget) noexcept;

    void* unk0;
    MiddleProcess* middleProcess;
    HighProcessData* high; // 0x10, CommonLib's AIProcess::high
    void* packageLock;
    struct TESPackage* package;
    uint32_t unk10[7];
    uint32_t unk34[8];
    float unk54;
    uint32_t unk58[4];
    TESForm* equippedObject[2];

    uint8_t pad88[0x137 - 0x88];

    int8_t movementType;
};

struct HighProcessData
{
    uint8_t pad0[0x218];
    char* strVoiceSubtitle;
    GameArray<std::tuple<uint32_t, void*>> KnowledgeArray; // BSTuple, std::tuple is prolly wrong
    uint8_t pad238[0x463 - 0x238];
    // A conversation with the player waiting to start (a queued greet). Queued by 140702600 (ID 39606), e.g. when the
    // player talks to an NPC who's still talking. The AI update (140704c70, ID 39637) calls SetDialogueWithPlayer(true,
    // greetIsForce, topic at +0x270) while greetPending is set, off the main thread, and clears it once that succeeds.
    // Verified in 1.7.104.
    bool greetIsForce; // 0x463
    bool greetPending; // 0x464
};

static_assert(offsetof(HighProcessData, KnowledgeArray) == 0x220);
static_assert(offsetof(HighProcessData, greetIsForce) == 0x463);
static_assert(offsetof(HighProcessData, greetPending) == 0x464);

static_assert(offsetof(AIProcess, movementType) == 0x137);
static_assert(offsetof(AIProcess, middleProcess) == 0x8);
static_assert(offsetof(AIProcess, high) == 0x10);
