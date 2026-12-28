#include <Interface/Menus/PartyDialogueMenu.h>

#include <Interface/Menus/DialogueMenu.h>
#include <Interface/UI.h>
#include <Services/PartyDialogueService.h>
#include <World.h>

// Confirmed in the 1.7.104 executable with Ghidra; the IDs resolve in the 1.6.1170 Address Library too, where the
// function bodies weren't compared.
//
// The game registers its dialogue menu with UI::Register (82086, 14116b200): (UI*, name, creator). The creator
// (51520, 14092bbe0) builds the menu, sets menu flags 0x4400 (kUpdateUsesCursor | kDontHideCursorWhenTopmost; no
// kPausesGame), input context 1 and depth 3, and loads the movie with BSScaleformManager::LoadMovie (82325, 14116fda0):
// (manager [402775], menu, &menu->uiMovie, "DialogueMenu", scale mode 2, background alpha 0). LoadMovie loads
// Interface/<name>.swf, creates the FxDelegate at IMenu+0x28, has it call Accept, and runs _root.InitExtensions, where
// the movie registers its callbacks.
//
// Menus open and close through UIMessageQueue::AddMessage (13631, 1401b47f0): (queue [400445], &name, type, data).
//
// The game's IMenu vtable (241959, 141a9a1f0) is used for the base behaviour: [0] destructor (82314; flag 0 releases the
// FxDelegate and the movie and frees nothing), [4] ProcessMessage (hands Scaleform input to the movie), [5]
// AdvanceMovie, [7] PreDisplay, [8] RefreshPlatform; [2], [3] and [6] are shared empty functions.
//
// Input reaches the movie as UI message 6 (kScaleformEvent): IMenu::ProcessMessage (14116ede0) passes the GFx event at
// data + 0x10 to the movie's HandleEvent (vtable +0x168) and returns kHandled, any other message kPassOn. The events
// come from a pool (141172b70) of { uint32 type, uint32 key code, ... }; KeyDown is 5 and KeyUp 6. Keyboard input is
// turned into them by 14095fcd0, which sends the "Cancel" user event (UserEvents +0x130, named in 140d04050) as key
// code 9, Tab, whatever key the control map binds to it. DialogueMenu.as closes on Tab (handleInput -> onCancelPress
// -> StartHideMenu -> CloseMenu).
//
// The player's controls look for the game's dialogue menu by name: PlayerControls' MenuOpenCloseEvent handler (42339,
// 1407ad900 + 0x590 = 1407ade90; the sink is PlayerControls + 0x8, singleton 400864) reacts to "Dialogue Menu" opening
// by saving and narrowing the controls (control map 140cefb30, 140cefaa0 with 0x800) and setting PlayerControls +0x1d8
// unless a gamepad is in use; closing restores the controls and clears the flag. While the flag is set, PlayerControls'
// input handler (42338, 1407ad900) turns the camera when the menu cursor is near an edge of the screen. The handler reads
// the event's menu name (+0x0, compared with the interned "Dialogue Menu") and whether it opens (+0x8), nothing else.
//
// Accept gets the callback names as GFx GStrings: built with 82562 (140cfc860), released by dropping the reference at
// (data & ~3) + 8 and, on the last one, freeing data & ~3 through the Scaleform heap (412058) at vtable +0x60, as
// GameDialogueMenu::Accept does.
namespace
{
using TRegister = void(UI* apUI, const char* apName, UI::TCreate* apCreate);
using TLoadMovie = bool(void* apManager, IMenu* apMenu, void** appMovieView, const char* apName, uint32_t aScaleMode, float aBackgroundAlpha);
using TAddMessage = void(void* apQueue, const BSFixedString* apMenu, uint32_t aType, void* apData);
using TGStringCtor = void*(uintptr_t* apString, const char* apText);

// The game's dialogue menu flags, as its creator sets them.
constexpr uint32_t kMenuFlags = IMenu::kUpdateUsesCursor | IMenu::kDontHideCursorWhenTopmost;
constexpr uint32_t kMenuModeContext = 1;

// What PlayerControls' MenuOpenCloseEvent handler reads.
struct MenuOpenCloseEventData
{
    BSFixedString MenuName;
    bool Opening;
};

using TMenuOpenCloseHandler = uint32_t(void* apSink, const MenuOpenCloseEventData* apEvent, void* apSource);

// Set on the UI's thread, read by our update and the debug view.
std::atomic<PartyDialogueMenu*> s_instance = nullptr;
bool s_registered = false;

const BSFixedString& GetMenuName() noexcept
{
    static const BSFixedString* s_name = new BSFixedString(PartyDialogueMenu::kName);
    return *s_name;
}

void* const* GetGameMenuVtable() noexcept
{
    POINTER_SKYRIMSE(uintptr_t, s_vtable, 241959);
    return reinterpret_cast<void* const*>(s_vtable.Get());
}

template <class TFunction> TFunction* GetBase(const size_t acSlot) noexcept
{
    return reinterpret_cast<TFunction*>(GetGameMenuVtable()[acSlot]);
}

void AddMessage(const uint32_t acType) noexcept
{
    POINTER_SKYRIMSE(void*, s_queue, 400445);
    POINTER_SKYRIMSE(TAddMessage, s_addMessage, 13631);

    if (void* pQueue = *s_queue.Get())
        s_addMessage.Get()(pQueue, &GetMenuName(), acType, nullptr);
}

void ReleaseGString(const uintptr_t acString) noexcept
{
    using TFree = void(void* apHeap, void* apData);

    POINTER_SKYRIMSE(void*, s_heap, 412058);

    const uintptr_t cData = acString & ~static_cast<uintptr_t>(3);
    if (!cData)
        return;

    auto* pRefCount = reinterpret_cast<volatile long*>(cData + 8);
    if (InterlockedDecrement(pRefCount) != 0)
        return;

    void* pHeap = *s_heap.Get();
    auto* pVtable = *reinterpret_cast<void***>(pHeap);
    reinterpret_cast<TFree*>(pVtable[0x60 / sizeof(void*)])(pHeap, reinterpret_cast<void*>(cData));
}

void ProcessCallback(FxDelegateHandler::CallbackProcessor* apProcessor, const char* apName, FxDelegateHandler::CallbackFn* apCallback) noexcept
{
    POINTER_SKYRIMSE(TGStringCtor, s_gstringCtor, 82562);

    uintptr_t name = 0;
    s_gstringCtor.Get()(&name, apName);
    apProcessor->Process(&name, apCallback);
    ReleaseGString(name);
}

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

// Cancel, which would close the menu, pressed (aDown) or released. The movie never gets it: the member steps out for a
// few seconds instead, see PartyDialogueMember::OnStepOut.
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

PartyDialogueMember& GetMember() noexcept
{
    return World::Get().GetPartyDialogueService().GetMember();
}

void OnTopicClicked(const FxDelegateArgs* apArgs)
{
    if (!apArgs || apArgs->numArgs != 1 || !apArgs->pArgs || apArgs->pArgs[0].GetType() != GFxValue::kNumber)
        return;

    if (const double cIndex = apArgs->pArgs[0].value.number; !(cIndex >= 0.0 && cIndex <= static_cast<double>(UINT32_MAX)))
        return;

    GetMember().OnTopicClicked(static_cast<uint32_t>(apArgs->pArgs[0].value.number));
}

void OnSkipText(const FxDelegateArgs*)
{
    GetMember().OnSkip();
}

void OnCloseMenu(const FxDelegateArgs*)
{
    GetMember().OnMenuClosed();
}

void OnFadeDone(const FxDelegateArgs*)
{
    // The movie fades out after CloseMenu, then asks to be taken down, as the game's dialogue menu does.
    PartyDialogueMenu::Close();
}
} // namespace

PartyDialogueMenu::PartyDialogueMenu() noexcept
{
    depthPriority = 3;
    uiMenuFlags = kMenuFlags;
    eInputContext = kMenuModeContext;
}

PartyDialogueMenu::~PartyDialogueMenu()
{
    if (s_instance == this)
        s_instance = nullptr;

    // Releases the movie and the FxDelegate. Nothing else here: the UI can release menus at exit, after STR's World
    // is gone, so PartyDialogueMember watches Get() instead of being told.
    using TDestructor = void*(IMenu*, uint64_t);
    GetBase<TDestructor>(0)(this, 0);
}

IMenu* PartyDialogueMenu::Create(UIMessage*)
{
    POINTER_SKYRIMSE(void*, s_manager, 402775);
    POINTER_SKYRIMSE(TLoadMovie, s_loadMovie, 82325);

    auto* pMenu = new PartyDialogueMenu();
    if (!s_loadMovie.Get()(*s_manager.Get(), pMenu, &pMenu->uiMovie, "DialogueMenu", 2, 0.f))
        spdlog::error("[PartyDialogue] Couldn't load Interface/DialogueMenu.swf for the party dialogue menu");

    s_instance = pMenu;
    return pMenu;
}

void PartyDialogueMenu::NotifyPlayerControls(const bool aOpening) noexcept
{
    POINTER_SKYRIMSE(uint8_t*, s_playerControls, 400864);
    POINTER_SKYRIMSE(TMenuOpenCloseHandler, s_handler, 42339);

    uint8_t* pControls = *s_playerControls.Get();
    if (!pControls)
        return;

    // The player's own dialogue menu is up as well: the game puts everything back when that one closes.
    if (!aOpening && GameDialogueMenu::IsOpen())
        return;

    const MenuOpenCloseEventData cEvent{BSFixedString("Dialogue Menu"), aOpening};
    s_handler.Get()(pControls + 0x8, &cEvent, nullptr);

    // The HUD's dialogue mode, as the game's dialogue menu sets it: its creator (51520) calls 51620 (140935090,
    // 140936340 with true) and its close (ProcessMessage 14092a5a0) 51621 (1409350a0, with false), both with
    // "DialogueMode". 140936340 queues a HUD Menu message (kind 0x17) that switches the HUD to that mode, which hides
    // the crosshair's activate prompt: without it the NPC's "Talk" prompt sat on top of the menu's speaker name.
    using THudMode = void(const char* apMode);
    POINTER_SKYRIMSE(THudMode, s_showHudMode, 51620);
    POINTER_SKYRIMSE(THudMode, s_hideHudMode, 51621);
    if (aOpening)
        s_showHudMode.Get()("DialogueMode");
    else
        s_hideHudMode.Get()("DialogueMode");

    // No zooming, nor scrolling into or out of first person, while the menu is up: the scroll wheel is the list's. The
    // control map only makes a user event of a key when every control group its mapping needs is enabled (140cef3b0
    // checks the mapping's flags against ControlMap +0x120), so with wheel zoom (0x200) off the wheel makes no Zoom
    // In/Out. ControlMap::ToggleControls (68545, 140cefaa0: map, flags, enable, also change the stored state). The
    // handler above stored the enabled controls on opening (140cefb30) and puts them back on closing (140cefb50), so
    // this goes away with the menu.
    if (aOpening)
    {
        using TToggleControls = void(void* apControlMap, uint32_t aFlags, bool aEnable, bool aStoreState);
        POINTER_SKYRIMSE(void*, s_controlMap, 400863);
        POINTER_SKYRIMSE(TToggleControls, s_toggleControls, 68545);
        constexpr uint32_t kWheelZoom = 1 << 9;

        if (void* pControlMap = *s_controlMap.Get())
            s_toggleControls.Get()(pControlMap, kWheelZoom, false, false);
    }
}

void PartyDialogueMenu::Register() noexcept
{
    if (s_registered)
        return;

    UI* pUI = UI::Get();
    if (!pUI)
        return;

    POINTER_SKYRIMSE(TRegister, s_register, 82086);
    s_register.Get()(pUI, kName, &PartyDialogueMenu::Create);
    s_registered = true;
    spdlog::info("[PartyDialogue] Registered {}", kName);
}

bool PartyDialogueMenu::IsRegistered() noexcept
{
    return s_registered;
}

void PartyDialogueMenu::Open() noexcept
{
    if (s_registered)
        AddMessage(UIMessage::kShow);
}

void PartyDialogueMenu::Close() noexcept
{
    if (s_registered)
        AddMessage(UIMessage::kHide);
}

PartyDialogueMenu* PartyDialogueMenu::Get() noexcept
{
    return s_instance;
}

void PartyDialogueMenu::Invoke(const char* apMethod, const GFxValue* apArgs, const uint32_t aCount) noexcept
{
    GameDialogueMenu::InvokeMovie(uiMovie, apMethod, apArgs, aCount);
}

void PartyDialogueMenu::Accept(CallbackProcessor* apProcessor)
{
    POINTER_SKYRIMSE(FxDelegateHandler::CallbackFn, s_playSound, 52934);

    ProcessCallback(apProcessor, "SkipText", &OnSkipText);
    ProcessCallback(apProcessor, "TopicClicked", &OnTopicClicked);
    ProcessCallback(apProcessor, "FadeDone", &OnFadeDone);
    ProcessCallback(apProcessor, "CloseMenu", &OnCloseMenu);
    // The game's own: plays the named UI sound, reads nothing but its one argument (140991e00).
    ProcessCallback(apProcessor, "PlaySound", s_playSound.Get());
}

void PartyDialogueMenu::PostCreate()
{
    GetBase<void(IMenu*)>(2)(this);
}

void PartyDialogueMenu::Unk_03()
{
    GetBase<void(IMenu*)>(3)(this);
}

UI_MESSAGE_RESULTS PartyDialogueMenu::ProcessMessage(UIMessage& aMessage)
{
    bool down = false;
    if (IsCloseKey(aMessage, down))
    {
        if (down)
            GetMember().OnStepOut();
        return UI_MESSAGE_RESULTS::kHandled;
    }

    return GetBase<UI_MESSAGE_RESULTS(IMenu*, UIMessage&)>(4)(this, aMessage);
}

void PartyDialogueMenu::AdvanceMovie(const float aInterval, const uint32_t aCurrentTime)
{
    GetBase<void(IMenu*, float, uint32_t)>(5)(this, aInterval, aCurrentTime);
}

void PartyDialogueMenu::PostDisplay()
{
    GetBase<void(IMenu*)>(6)(this);
}

void PartyDialogueMenu::PreDisplay()
{
    GetBase<void(IMenu*)>(7)(this);
}

void PartyDialogueMenu::RefreshPlatform()
{
    GetBase<void(IMenu*)>(8)(this);
}
