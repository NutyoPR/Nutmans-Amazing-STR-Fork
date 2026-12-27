#pragma once

#include <Interface/IMenu.h>

struct UIMessage;

/**
 * @brief Engine glue for the game's own dialogue menu ("Dialogue Menu"), and for the movie both it and
 * PartyDialogueMenu show.
 *
 * The game talks to the menu's movie (DialogueMenu.swf) through a small set of calls, the same in vanilla, Enderal and
 * the UI mods we checked: see the hooks' notes in the .cpp. The hooks here only report and hold things back; PartyDialogueService
 * decides. Addresses and layouts are in the .cpp, with where each one was confirmed.
 */
namespace GameDialogueMenu
{
// Calls the game makes into the movie that the party mirrors. Each one takes the arguments the movie's
// gfx.io.GameDelegate callback of the same name takes (DialogueMenu.as, InitExtensions).
inline constexpr const char* kSetSpeakerName = "SetSpeakerName";             // (name)
inline constexpr const char* kShowDialogueText = "ShowDialogueText";         // (text)
inline constexpr const char* kHideDialogueText = "HideDialogueText";         // ()
inline constexpr const char* kPopulateDialogueList = "PopulateDialogueList"; // (text, isNew, topicIndex)..., selectedIndex|-1
inline constexpr const char* kShowDialogueList = "ShowDialogueList";         // (newList, hideExitButton)
inline constexpr const char* kNotifyVoiceReady = "NotifyVoiceReady";         // (): lets the player click after SetClickDelay's time
inline constexpr const char* kStartHideMenu = "StartHideMenu";               // (): fades out, then calls CloseMenu and FadeDone

[[nodiscard]] bool IsOpen() noexcept;
[[nodiscard]] IMenu* Get() noexcept;

// Calls a method of a dialogue movie the way the game does. apArgs may be null when aCount is 0.
void InvokeMovie(void* apMovieView, const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept;
// Calls an ActionScript function of the movie by its path ("_root.DialogueMenu_mc.TopicListHolder.gotoAndPlay"), with "this"
// the object it's a member of. False if there's no such function (yet).
bool InvokePath(void* apMovieView, const char* apPath, const GFxValue* apArgs, uint32_t aCount) noexcept;

// Plays a topic or skips the current line as if the player had clicked it now, bypassing the hooks.
// Main thread only. False if the menu isn't open.
bool PlayTopic(uint32_t aTopicIndex) noexcept;
bool PlaySkip() noexcept;

// How long the menu ignores clicks after kNotifyVoiceReady. The game's own 750 ms swallowed clicks: people click again as
// soon as they've read a line. A new list waits longer, so that a click meant for the line before doesn't pick an option.
inline constexpr double kLineClickDelay = 100.0;
inline constexpr double kListClickDelay = 400.0;
void SetClickDelay(void* apMovieView, double aDelay) noexcept;

// The key a message presses (aDown) or releases in the movie. False if it's no key.
bool GetKeyEvent(const UIMessage& acMessage, uint32_t& aKey, bool& aDown) noexcept;
// A key that would move the selection, but is walking the player instead (see FreeMovement).
[[nodiscard]] bool IsWalkingKey(const UIMessage& acMessage) noexcept;

// Makes the open menu accept a click again (it takes one per line), see kNotifyVoiceReady.
void AllowClick() noexcept;
} // namespace GameDialogueMenu
