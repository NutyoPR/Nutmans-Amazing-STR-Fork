#pragma once

struct TESObjectREFR;

struct MenuTopicManager
{
    static MenuTopicManager* Get() noexcept;
    static bool IsPlayerDialogueSpeaker(const TESObjectREFR* apSpeaker) noexcept;

    /**
     * @brief Ends what is left of a conversation that was open when a save was loaded. Call once the save is loaded.
     *
     * Loading (1405f14b0 in 1.7.104) forgets the speaker but not menuOpen, and the conversation's own end does nothing
     * without a speaker. The flag then stays until the game is closed, and no NPC can greet the player (14072d690).
     */
    static void ClearAfterLoad() noexcept;

    bool IsCurrentSpeaker(const BSPointerHandle<TESObjectREFR>& acHandle) const noexcept
    {
        return menuOpen && acHandle && speaker.handle.iBits == acHandle.handle.iBits;
    }

    // One topic of the dialogue menu. The menu's topicIndex counts these from the first one (the second if
    // skipFirstOption), hidden ones included. Layout confirmed in 1.7.104 (the option iterator 1405ee620/1405ee6a0 and
    // the menu's populate).
    struct DialogueOption
    {
        const char* text;              // 0x00 BSString
        uint8_t pad8[0x28 - 0x8];
        struct TESQuest* parentQuest;  // 0x28
        // The line the option plays: the option's constructor (1405ed830 in 1.7.104) stores it here, reads its said flag
        // (+0x3A) for the option's "new" and builds the responses from it.
        struct TESTopicInfo* topicInfo; // 0x30
        uint8_t pad38[0x4A - 0x38];
        bool hidden;                   // 0x4A
    };

    uint8_t pad0[0x20];
    GameList<DialogueOption>* pOptions;

    uint8_t pad28[0x68 - 0x28];
    BSPointerHandle<TESObjectREFR> speaker;
    uint8_t pad6C[0xB1 - 0x6C];
    bool menuOpen;
    uint8_t padB2[0xB7 - 0xB2];
    bool skipFirstOption; // 0xB7
};

static_assert(offsetof(MenuTopicManager::DialogueOption, parentQuest) == 0x28);
static_assert(offsetof(MenuTopicManager::DialogueOption, topicInfo) == 0x30);
static_assert(offsetof(MenuTopicManager::DialogueOption, hidden) == 0x4A);
static_assert(offsetof(MenuTopicManager, skipFirstOption) == 0xB7);

static_assert(offsetof(MenuTopicManager, pOptions) == 0x20);
static_assert(offsetof(MenuTopicManager, speaker) == 0x68);
static_assert(offsetof(MenuTopicManager, menuOpen) == 0xB1);
