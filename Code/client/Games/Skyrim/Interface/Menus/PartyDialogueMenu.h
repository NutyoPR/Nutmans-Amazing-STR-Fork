#pragma once

#include <Interface/IMenu.h>

/**
 * @brief A party member's copy of the leader's dialogue menu.
 *
 * STR's own menu, registered as kName, that loads the same movie as the game's dialogue menu (Interface/DialogueMenu.swf,
 * so it looks like whatever dialogue UI the player has installed). Nothing on this game is in a conversation: what the
 * movie shows comes from the leader's game, and what the player clicks goes back as a vote, through
 * PartyDialogueService. It doesn't pause the game, as the game's own dialogue menu doesn't.
 */
struct PartyDialogueMenu final : IMenu
{
    static constexpr const char* kName = "STR Party Dialogue Menu";

    // Registers the menu with the UI. Once, from the main thread, after the UI exists.
    static void Register() noexcept;
    [[nodiscard]] static bool IsRegistered() noexcept;

    static void Open() noexcept;
    static void Close() noexcept;
    // The open instance, if any. Main thread only.
    [[nodiscard]] static PartyDialogueMenu* Get() noexcept;
    // Tells the player's controls the party dialogue menu opened or closed, as the game's own dialogue menu does. Main
    // thread, once per opening and once per closing.
    static void NotifyPlayerControls(bool aOpening) noexcept;

    // Calls a method of this menu's movie, see GameDialogueMenu::InvokeMovie.
    void Invoke(const char* apMethod, const GFxValue* apArgs = nullptr, uint32_t aCount = 0) noexcept;

    ~PartyDialogueMenu() override;

    void Accept(CallbackProcessor* apProcessor) override;
    void PostCreate() override;
    void Unk_03() override;
    UI_MESSAGE_RESULTS ProcessMessage(UIMessage& aMessage) override;
    void AdvanceMovie(float aInterval, uint32_t aCurrentTime) override;
    void PostDisplay() override;
    void PreDisplay() override;
    void RefreshPlatform() override;

private:
    PartyDialogueMenu() noexcept;

    static IMenu* Create(UIMessage* apMessage);
};
