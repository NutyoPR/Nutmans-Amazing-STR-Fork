#include <Interface/Menus/DialogueMenu.h>

#include <Interface/UI.h>
#include <Services/PartyDialogueService.h>
#include <World.h>

#include <cmath>

// Confirmed in the 1.7.104 executable with Ghidra; the IDs resolve in the 1.6.1170 Address Library too, where the
// function bodies weren't compared (no 1.6.1170 executable to hand).
//
// FxDelegate::Invoke (82640, 14117a9d0) is how every menu calls into its movie: it asks the args for their values,
// puts the method name in the first slot, and calls the movie root's invoke (82665, 140d00380) with the method "call",
// the name of the ExternalInterface callback gfx.io.GameDelegate registers. DialogueMenu's populate (51515,
// 14092b0d0) calls it with "PopulateDialogueList" and "ShowDialogueList" on IMenu::uiMovie.
//
// GameDialogueMenu::Accept (14092a980) registers SkipText (51508, 14092ab30), TopicClicked (51509, 14092ab70), FadeDone,
// CloseMenu and PlaySound. TopicClicked checks pHandler, numArgs == 1 and a number argument, then plays the topic under
// MenuTopicManager's lock (PlayDialogueOption, 35269). SkipText takes the same lock and skips (35290). Neither reads
// anything else from the args, so calling them later with args built here is the same as the click.
//
// The movie invoke (82665) calls a method registered as an ExternalInterface callback by that name ("call", the one
// gfx.io.GameDelegate registers) if there is one (140d50f80, then 140d4b180); any other name goes to 140d62f20 ->
// 140d268e0, which looks the name up as a variable in the movie's root environment (140d27e80, which also yields the
// object holding it) and calls the function found with that object as "this" (140d26750). That lookup is the one AS2
// paths go through ("_root.a.b"); that it takes dotted paths is Scaleform's documented Invoke behaviour, not traced
// further in the binary.
//
// Input reaches the movie as UI message 6 (kScaleformEvent): IMenu::ProcessMessage (14116ede0) passes the GFx event at
// data + 0x10 to the movie's HandleEvent (vtable +0x168) and returns kHandled, any other message kPassOn. The events
// come from a pool (141172b70) of { uint32 type, uint32 key code, ... }; KeyDown is 5 and KeyUp 6. Keyboard input is
// turned into them by 14095fcd0, which sends the "Cancel" user event (UserEvents +0x130, named in 140d04050) as key
// code 9, Tab, whatever key the control map binds to it. DialogueMenu.as closes on Tab (handleInput -> onCancelPress
// -> StartHideMenu -> CloseMenu), or skips the line while no topics have been listed yet.
//
// ShowDialogueList's hideExitButton is MenuTopicManager +0x30 != 0 (1405efe90 -> 14098e4e0): the line that was just
// said has its own answers (1405f04b0 lists that info's linked topics). It only hides the button: Tab still closes the
// menu, and the game's CloseMenu (51511, 14092ac70) doesn't check either. Some of those lines are meant to be left: they
// have a Walk Away topic, see MenuTopicManager::CanWalkAway.
namespace
{
// The args FxDelegate::Invoke gets. Slot 1 of the vtable hands out the values and their count; slot 0 of the values is
// left free for the method name (FxResponseArgs<N>: values at +8, count at +0x50; FxResponseArgsList: pointer at +8,
// count at +0x10; both checked).
struct FxResponseArgsBase
{
    virtual ~FxResponseArgsBase() = default;
    virtual uint32_t GetValues(GFxValue** appValues) = 0;
};

using TInvoke = void(void* apMovieView, const char* apMethod, FxResponseArgsBase& aArgs);
using TMovieInvoke = bool(void* apMovieView, const char* apMethod, const GFxValue* apArgs, uint32_t aCount);
using TProcessMessage = UI_MESSAGE_RESULTS(IMenu* apMenu, UIMessage& aMessage);

TInvoke* RealInvoke = nullptr;
FxDelegateHandler::CallbackFn* RealTopicClicked = nullptr;
FxDelegateHandler::CallbackFn* RealSkipText = nullptr;
TProcessMessage* RealProcessMessage = nullptr;

// GFx event types and key code, see above.
constexpr uint32_t kGfxKeyDown = 5;
constexpr uint32_t kGfxKeyUp = 6;
constexpr uint32_t kGfxKeyTab = 9;

// What UI message 6 carries: BSUIScaleformData, the GFx event at +0x10.
struct ScaleformMessageData
{
    void* vtable;
    uint64_t unk08;
    const uint32_t* pEvent;
};
static_assert(offsetof(ScaleformMessageData, pEvent) == 0x10);

// Set while PlayTopic/PlaySkip call the real handlers, so the hooks let them through.
thread_local bool t_bypass = false;

const BSFixedString& GetMenuName() noexcept
{
    // Leaked on purpose: a static BSFixedString would be released after the game's string cache at exit.
    static const BSFixedString* s_name = new BSFixedString("Dialogue Menu");
    return *s_name;
}

bool IsMirroredCall(const char* apMethod) noexcept
{
    if (!apMethod)
        return false;

    for (const char* pName :
         {GameDialogueMenu::kSetSpeakerName, GameDialogueMenu::kShowDialogueText, GameDialogueMenu::kHideDialogueText, GameDialogueMenu::kPopulateDialogueList,
          GameDialogueMenu::kShowDialogueList, GameDialogueMenu::kNotifyVoiceReady})
    {
        if (std::strcmp(apMethod, pName) == 0)
            return true;
    }

    return false;
}

void HookInvoke(void* apMovieView, const char* apMethod, FxResponseArgsBase& aArgs)
{
    if (IsMirroredCall(apMethod))
    {
        const IMenu* pMenu = GameDialogueMenu::Get();
        if (pMenu && pMenu->uiMovie == apMovieView)
        {
            GFxValue* pValues = nullptr;
            const uint32_t cCount = aArgs.GetValues(&pValues);
            // Skip the slot reserved for the method name.
            if (pValues && cCount >= 1)
                World::Get().GetPartyDialogueService().OnDialogueMenuCall(apMethod, pValues + 1, cCount - 1);
        }
    }

    RealInvoke(apMovieView, apMethod, aArgs);
}

void HookTopicClicked(const FxDelegateArgs* apArgs)
{
    if (t_bypass || !apArgs || apArgs->numArgs != 1 || !apArgs->pArgs || apArgs->pArgs[0].GetType() != GFxValue::kNumber)
        return RealTopicClicked(apArgs);

    // A topic index; anything else is the game's to deal with.
    const double cNumber = apArgs->pArgs[0].value.number;
    if (!std::isfinite(cNumber) || cNumber < 0.0 || cNumber > static_cast<double>(UINT32_MAX))
        return RealTopicClicked(apArgs);

    const uint32_t cIndex = static_cast<uint32_t>(cNumber);
    uint32_t playIndex = cIndex;
    if (!World::Get().GetPartyDialogueService().GetLeader().OnTopicClicked(cIndex, playIndex))
        return;

    if (playIndex == cIndex)
        return RealTopicClicked(apArgs);

    GFxValue value{};
    value.type = GFxValue::kNumber;
    value.value.number = playIndex;

    FxDelegateArgs args = *apArgs;
    args.pArgs = &value;
    RealTopicClicked(&args);
}

void HookSkipText(const FxDelegateArgs* apArgs)
{
    if (t_bypass || World::Get().GetPartyDialogueService().GetLeader().OnSkip())
        RealSkipText(apArgs);
}

UI_MESSAGE_RESULTS HookProcessMessage(IMenu* apMenu, UIMessage& aMessage)
{
    bool down = false;
    if (GameDialogueMenu::IsCloseKey(aMessage, down) && down && !World::Get().GetPartyDialogueService().GetLeader().OnCancel())
        return UI_MESSAGE_RESULTS::kHandled;

    return RealProcessMessage(apMenu, aMessage);
}
} // namespace

namespace GameDialogueMenu
{
bool IsOpen() noexcept
{
    const UI* pUI = UI::Get();
    return pUI && pUI->GetMenuOpen(GetMenuName());
}

bool IsCloseKey(const UIMessage& acMessage, bool& aDown) noexcept
{
    if (acMessage.eType != UIMessage::kScaleformEvent || !acMessage.data)
        return false;

    const uint32_t* pEvent = static_cast<const ScaleformMessageData*>(acMessage.data)->pEvent;
    if (!pEvent || (pEvent[0] != kGfxKeyDown && pEvent[0] != kGfxKeyUp))
        return false;

    aDown = pEvent[0] == kGfxKeyDown;
    return pEvent[1] == kGfxKeyTab;
}

IMenu* Get() noexcept
{
    UI* pUI = UI::Get();
    return pUI ? pUI->FindMenuByName(GetMenuName()) : nullptr;
}

void InvokeMovie(void* apMovieView, const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept
{
    if (!apMovieView || !apMethod)
        return;

    POINTER_SKYRIMSE(TMovieInvoke, s_movieInvoke, 82665);

    // Same layout FxDelegate::Invoke hands over: the method name first, then the arguments.
    Vector<GFxValue> values(aCount + 1);
    values[0].type = GFxValue::kString;
    values[0].value.pString = apMethod;
    for (uint32_t i = 0; i < aCount; ++i)
        values[i + 1] = apArgs[i];

    s_movieInvoke.Get()(apMovieView, "call", values.data(), static_cast<uint32_t>(values.size()));
}

bool InvokePath(void* apMovieView, const char* apPath, const GFxValue* apArgs, uint32_t aCount) noexcept
{
    if (!apMovieView || !apPath)
        return false;

    POINTER_SKYRIMSE(TMovieInvoke, s_movieInvoke, 82665);
    return s_movieInvoke.Get()(apMovieView, apPath, apArgs, aCount);
}

bool PlayTopic(const uint32_t aTopicIndex) noexcept
{
    IMenu* pMenu = Get();
    if (!pMenu)
        return false;

    GFxValue value{};
    value.type = GFxValue::kNumber;
    value.value.number = aTopicIndex;

    FxDelegateArgs args{};
    args.pHandler = pMenu;
    args.pMovieView = pMenu->uiMovie;
    args.pArgs = &value;
    args.numArgs = 1;

    t_bypass = true;
    RealTopicClicked(&args);
    t_bypass = false;
    return true;
}

bool PlaySkip() noexcept
{
    IMenu* pMenu = Get();
    if (!pMenu)
        return false;

    FxDelegateArgs args{};
    args.pHandler = pMenu;
    args.pMovieView = pMenu->uiMovie;

    t_bypass = true;
    RealSkipText(&args);
    t_bypass = false;
    return true;
}

void AllowClick() noexcept
{
    if (const IMenu* pMenu = Get())
        InvokeMovie(pMenu->uiMovie, kNotifyVoiceReady, nullptr, 0);
}
} // namespace GameDialogueMenu

static TiltedPhoques::Initializer s_dialogueMenuInit(
    []()
    {
        POINTER_SKYRIMSE(TInvoke, s_invoke, 82640);
        POINTER_SKYRIMSE(FxDelegateHandler::CallbackFn, s_topicClicked, 51509);
        POINTER_SKYRIMSE(FxDelegateHandler::CallbackFn, s_skipText, 51508);
        POINTER_SKYRIMSE(TProcessMessage, s_processMessage, 51506);

        RealInvoke = s_invoke.Get();
        RealTopicClicked = s_topicClicked.Get();
        RealSkipText = s_skipText.Get();
        RealProcessMessage = s_processMessage.Get();

        TP_HOOK(&RealInvoke, HookInvoke);
        TP_HOOK(&RealTopicClicked, HookTopicClicked);
        TP_HOOK(&RealSkipText, HookSkipText);
        TP_HOOK(&RealProcessMessage, HookProcessMessage);
    });
