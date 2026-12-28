#include <Services/PartyDialogueOverlay.h>

#include <Interface/Menus/DialogueMenu.h>
#include <Services/ImguiService.h>
#include <Services/NameTagService.h>
#include <Services/PartyDialogueCommon.h>

#include <Renderer.h>
#include <Systems/ImageTexture.h>
#include <World.h>

#include <imgui_internal.h>

// The menu's names are the same in the vanilla, Enderal, SkyUI and Vel'dun dialogue menus (DialogueMenu.as and its
// DialogueCenteredList). The list shows its options in the clips Entry0, Entry1 and so on; itemIndex is an option's place
// in the list, which is its place in PopulateDialogueList and so in State::Topics.
namespace
{
#define DIALOGUE_MENU "_root.DialogueMenu_mc"
constexpr const char* kMenu = DIALOGUE_MENU;
constexpr const char* kMenuState = DIALOGUE_MENU ".eMenuState";
constexpr const char* kMenuAlpha = DIALOGUE_MENU "._alpha";
constexpr const char* kPlatform = DIALOGUE_MENU ".ExitButton.CurrentPlatform";
constexpr const char* kStartProgressTimer = DIALOGUE_MENU ".StartProgressTimer";
constexpr const char* kSelectionClick = DIALOGUE_MENU ".onSelectionClick";
constexpr const char* kOriginalSelectionClick = DIALOGUE_MENU ".STR_OriginalSelectionClick";

constexpr const char* kHolder = DIALOGUE_MENU ".TopicListHolder";
constexpr const char* kHolderAlpha = DIALOGUE_MENU ".TopicListHolder._alpha";
constexpr const char* kHolderPlay = DIALOGUE_MENU ".TopicListHolder.gotoAndPlay";
constexpr const char* kCopyVisible = DIALOGUE_MENU ".TopicListHolder.TextCopy_mc._visible";
constexpr const char* kCopyY = DIALOGUE_MENU ".TopicListHolder.TextCopy_mc._y";
constexpr const char* kCopySetText = DIALOGUE_MENU ".TopicListHolder.TextCopy_mc.textField.SetText";
constexpr const char* kCopyTextY = DIALOGUE_MENU ".TopicListHolder.TextCopy_mc.textField._y";

constexpr const char* kList = DIALOGUE_MENU ".TopicListHolder.List_mc";
constexpr const char* kListY = DIALOGUE_MENU ".TopicListHolder.List_mc._y";
constexpr const char* kListSelected = DIALOGUE_MENU ".TopicListHolder.List_mc.iSelectedIndex";
constexpr const char* kSelectedTopic = DIALOGUE_MENU ".TopicListHolder.List_mc.selectedEntry.topicIndex";
constexpr const char* kListMaxShown = DIALOGUE_MENU ".TopicListHolder.List_mc.iMaxItemsShown";
constexpr const char* kListUpdate = DIALOGUE_MENU ".TopicListHolder.List_mc.UpdateList";
constexpr const char* kListSelectTopic = DIALOGUE_MENU ".TopicListHolder.List_mc.SetSelectedTopic";
constexpr const char* kListMiddleY = DIALOGUE_MENU ".TopicListHolder.List_mc.Entry4._y";

// getTextFormat returns an object: it's kept in the movie so its members can be read by path.
constexpr const char* kGetFormat = DIALOGUE_MENU ".TopicListHolder.List_mc.Entry0.textField.getTextFormat";
constexpr const char* kFormat = DIALOGUE_MENU ".STR_OptionFormat";
constexpr const char* kFormatSize = DIALOGUE_MENU ".STR_OptionFormat.size";
constexpr const char* kFormatAlign = DIALOGUE_MENU ".STR_OptionFormat.align";

constexpr const char* kSubtitle = DIALOGUE_MENU ".SubtitleText";
#undef DIALOGUE_MENU

// DialogueMenu.eMenuState
constexpr int32_t kShowGreeting = 0;
constexpr int32_t kTopicListShown = 1;
constexpr int32_t kTopicClicked = 2;
// The list is sliding in; its timeline sets kTopicListShown at the end.
constexpr int32_t kTransitioning = 3;

constexpr uint32_t kWhite = 0xF2EEE6;
constexpr uint32_t kGrey = 0x77736C;
constexpr uint32_t kGold = 0xD9B55E;
constexpr uint32_t kDim = 0x4A4A4A;

constexpr auto kIdleAfter = std::chrono::seconds(5);
// The menu isn't being updated any more (a loading screen, say): its last frame mustn't stay on screen.
constexpr auto kFrameLifetime = std::chrono::milliseconds(250);

constexpr float kDefaultOptionSize = 22.f;
// Text sizes, as parts of the options'.
constexpr float kNameSize = 0.72f;
constexpr float kSkipSize = 0.62f;
constexpr float kSkipAlpha = 0.7f;
// The crown, as parts of the name's text size, as on the name tags.
constexpr float kCrownSize = 0.8f;
constexpr float kCrownGap = 0.25f;

// Stage pixels.
constexpr float kNamesAfterText = 20.f;
constexpr float kNameGap = 14.f;
constexpr float kNarrowNameGap = 8.f;
constexpr float kSkipUnderSubtitle = 10.f;
// Empty space a Flash text field keeps on each side of its text. The distances here are between text fields.
constexpr float kFieldMargin = 2.f;
// The game keeps its menus this far from the screen's edge (BSScaleformManager::LoadMovie's safe area).
constexpr float kSafeMargin = 15.f;
constexpr size_t kMinNameLength = 5;

// Flash sizes text by its em square, ImGui by the font's line height, which is 950 of the em's 1000 units in the name tag
// font. Flash gives a line about 1.2 em.
constexpr float kFontHeightPerEm = 0.95f;
constexpr float kFlashLineHeight = 1.2f;

struct Path
{
    Path(const char* apParent, const char* apMember) noexcept { *fmt::format_to_n(m_text, std::size(m_text) - 1, "{}.{}", apParent, apMember).out = 0; }
    operator const char*() const noexcept { return m_text; }

private:
    char m_text[160];
};

struct EntryPath
{
    explicit EntryPath(const uint32_t aClip) noexcept { *fmt::format_to_n(m_text, std::size(m_text) - 1, "{}.Entry{}", kList, aClip).out = 0; }
    operator const char*() const noexcept { return m_text; }

private:
    char m_text[96];
};

// Calls aCallback(clip path, topic index) for every option on screen, until it returns false.
template <class TFindTopic, class TCallback> void ForEachEntry(const DialogueMovie& acMovie, const TFindTopic& acFindTopic, const TCallback& acCallback) noexcept
{
    const uint32_t cCount = static_cast<uint32_t>(std::clamp(acMovie.GetNumber(kListMaxShown).value_or(0.0), 0.0, 64.0));
    for (uint32_t i = 0; i < cCount; ++i)
    {
        const EntryPath cEntry(i);
        if (!acMovie.GetBool(Path(cEntry, "_visible")))
            continue;

        const int32_t cTopic = acFindTopic(acMovie.GetNumber(Path(cEntry, "itemIndex")).value_or(-1.0));
        if (cTopic >= 0 && !acCallback(cEntry, cTopic))
            return;
    }
}

size_t CountLetters(const std::string& acText) noexcept
{
    return static_cast<size_t>(ImTextCountCharsFromUtf8(acText.c_str(), acText.c_str() + acText.size()));
}
} // namespace

// The scale, font and colours for one frame.
struct PartyDialogueOverlay::Pen
{
    [[nodiscard]] float X(const float aStageX) const noexcept { return (aStageX - Visible.Left) * ScaleX; }
    [[nodiscard]] float Y(const float aStageY) const noexcept { return (aStageY - Visible.Top) * ScaleY; }
    // ImGui's size for text of a Flash size.
    [[nodiscard]] float FontSize(const float aFlashSize) const noexcept { return aFlashSize * kFontHeightPerEm * ScaleY; }

    [[nodiscard]] float Measure(const float aFontSize, const std::string& acText) const noexcept
    {
        return pFont->CalcTextSizeA(aFontSize, FLT_MAX, 0.f, acText.c_str(), acText.c_str() + acText.size()).x;
    }

    void Text(const float aFontSize, const ImVec2 aPosition, const ImU32 aColour, const std::string& acText) const noexcept
    {
        pDrawList->AddText(pFont, aFontSize, aPosition, aColour, acText.c_str(), acText.c_str() + acText.size());
    }

    // The first aLetters of a name, and an ellipsis if there were more.
    [[nodiscard]] std::string Shorten(const std::string& acName, const size_t aLetters) const noexcept
    {
        if (CountLetters(acName) <= aLetters)
            return acName;

        const char* pText = acName.c_str();
        const char* const pEnd = pText + acName.size();
        for (size_t i = 0; i < aLetters && pText < pEnd; ++i)
        {
            unsigned int letter = 0;
            pText += ImTextCharFromUtf8(&letter, pText, pEnd);
        }
        return std::string(acName.c_str(), pText) + (pFont->FindGlyphNoFallback(static_cast<ImWchar>(0x2026)) ? "\xE2\x80\xA6" : "...");
    }

    ImDrawList* pDrawList;
    ImFont* pFont;
    DialogueMovie::Rect Visible;
    float ScaleX;
    float ScaleY;
};

namespace
{
template <class TColour> TColour MakeColour(const uint32_t aRgb) noexcept
{
    return {static_cast<float>(aRgb >> 16 & 0xFF), static_cast<float>(aRgb >> 8 & 0xFF), static_cast<float>(aRgb & 0xFF)};
}

template <class TColour> ImU32 WithAlpha(const TColour& acColour, const float aAlpha) noexcept
{
    const auto toByte = [](const float aValue)
    {
        return static_cast<int>(std::lround(std::clamp(aValue, 0.f, 255.f)));
    };
    return IM_COL32(toByte(acColour.R), toByte(acColour.G), toByte(acColour.B), toByte(aAlpha * 255.f));
}
} // namespace

void PartyDialogueOverlay::ClickHandler::Call(const Params& acParams)
{
    if (auto* pOverlay = static_cast<PartyDialogueOverlay*>(acParams.pUserData))
        pOverlay->OnMenuClick(acParams);
}

PartyDialogueOverlay::PartyDialogueOverlay(World& aWorld, Listener& aListener) noexcept
    : m_world(aWorld)
    , m_listener(aListener)
{
    m_drawConnection = m_world.ctx().at<ImguiService>().OnDraw.connect<&PartyDialogueOverlay::OnDraw>(this);
}

PartyDialogueOverlay::State PartyDialogueOverlay::MakeState(World& aWorld, const DialogueSnapshot& acSnapshot, const uint32_t aLeaderId, const uint32_t aLocalId) noexcept
{
    State state{};
    state.TurnSeq = acSnapshot.TurnSeq;
    for (const auto& cTopic : acSnapshot.Topics)
        state.Topics.push_back(cTopic.Index);
    state.Picked = acSnapshot.PickShown ? acSnapshot.PickedIndex : -1;
    state.LineUp = acSnapshot.IsLineUp();

    if (acSnapshot.Participants.size() < 2)
        return state;

    // The list is up with two options or more, and nothing is picked yet.
    state.Voting = acSnapshot.Topics.size() > 1 && acSnapshot.ListShown && !acSnapshot.PickShown;
    state.SkipCount = static_cast<uint32_t>(acSnapshot.SkipVoters.size());
    state.SelfSkipped = PartyDialogue::Contains(acSnapshot.SkipVoters, aLocalId);

    for (const uint32_t cId : acSnapshot.Participants)
    {
        Player player{};
        player.Id = cId;
        player.Name = PartyDialogue::GetPlayerName(aWorld, cId, aLocalId);
        for (const auto& cTopic : acSnapshot.Topics)
        {
            if (PartyDialogue::Contains(cTopic.Hovering, cId))
                player.Hover = static_cast<int32_t>(cTopic.Index);
            if (PartyDialogue::Contains(cTopic.Voters, cId))
                player.Vote = static_cast<int32_t>(cTopic.Index);
        }
        player.IsIdle = PartyDialogue::Contains(acSnapshot.IdlePlayers, cId);
        player.IsLeader = cId == aLeaderId;
        player.IsSelf = cId == aLocalId;
        state.Players.push_back(std::move(player));
    }

    return state;
}

void PartyDialogueOverlay::SetState(State aState) noexcept
{
    // The next list is no place for the last one's pick.
    if (aState.TurnSeq != m_state.TurnSeq)
        m_pendingPlay.reset();
    m_state = std::move(aState);
    m_hasState = true;
}

void PartyDialogueOverlay::Reset() noexcept
{
    m_hasState = false;
    m_state = {};
    m_pMovieView = nullptr;
    m_prepared = false;
    m_warnedAboutClicks = false;
    m_optionSize = 0.f;
    m_optionAlign.clear();
    m_shownPick = -1;
    m_pendingPlay.reset();
    m_hover.reset();
    m_idle = false;
    m_tags.clear();

    std::scoped_lock lock(m_frameMutex);
    m_frame = {};
}

void PartyDialogueOverlay::Update(void* apMovieView, const double aDelta) noexcept
{
    if (!m_hasState)
        return;

    // Another menu: everything has to be set up in it again. The state is still the conversation's.
    if (apMovieView != m_pMovieView)
    {
        State state = std::move(m_state);
        // Idling starts over with the menu.
        if (m_idle)
            m_listener.OnIdle(false);
        Reset();
        SetState(std::move(state));
        m_pMovieView = apMovieView;
        m_activeAt = Clock::now();
    }

    const DialogueMovie cMovie(apMovieView);
    const auto cMenuState = cMovie.GetNumber(kMenuState);
    if (!cMenuState)
        return;

    PrepareMovie(cMovie);
    PlayPending(cMovie);

    const int32_t cState = static_cast<int32_t>(*cMenuState);
    const bool cListShown = cState == kTopicListShown;
    ShowPick(cMovie, cListShown);
    TrackLocalPlayer(cMovie, cListShown);

    Frame frame{};
    frame.UpdatedAt = Clock::now();
    frame.Visible = cMovie.GetVisibleRect();
    frame.OptionSize = m_optionSize > 0.f ? m_optionSize : kDefaultOptionSize;
    frame.MenuAlpha = cMovie.GetFloat(kMenuAlpha, 100.f) / 100.f;
    frame.ListAlpha = frame.MenuAlpha * cMovie.GetFloat(kHolderAlpha, 100.f) / 100.f;

    // ImGui draws over every menu: nothing shows while one of the player's own is over the conversation.
    if (PartyDialogue::IsOwnMenuOpen())
        frame.MenuAlpha = frame.ListAlpha = 0.f;

    const Transform cMenu{
        cMovie.GetFloat(Path(kMenu, "_x")), cMovie.GetFloat(Path(kMenu, "_y")), cMovie.GetFloat(Path(kMenu, "_xscale"), 100.f) / 100.f,
        cMovie.GetFloat(Path(kMenu, "_yscale"), 100.f) / 100.f};
    const bool cListUp = cListShown || m_state.Picked >= 0;
    UpdateTags(frame, cListUp, aDelta);
    if (std::any_of(m_tags.begin(), m_tags.end(), [](const Tag& acTag) { return acTag.Topic >= 0; }))
        ReadRows(frame, cMovie, cMenu);

    // Names whose option isn't on screen fade out, and so do the names on the other options once one is picked.
    for (auto& tag : m_tags)
    {
        const bool cHasRow = std::any_of(frame.Rows.begin(), frame.Rows.end(), [&tag](const Row& acRow) { return acRow.Topic == tag.Topic; });
        if (!cHasRow)
            tag.Topic = -1;
        const float cWanted = !cHasRow || (m_state.Picked >= 0 && tag.Topic != m_state.Picked) ? 0.f : 1.f;
        tag.Fade += (cWanted - tag.Fade) * std::min(1.f, static_cast<float>(std::min(aDelta, 0.1) / 0.12));
    }
    frame.Tags = m_tags;

    ReadSkipLine(frame, cMovie, cMenu, cState);

    std::scoped_lock lock(m_frameMutex);
    m_frame = std::move(frame);
}

void PartyDialogueOverlay::PrepareMovie(const DialogueMovie& acMovie) noexcept
{
    if (m_optionSize <= 0.f)
        ReadOptionFormat(acMovie);

    if (m_prepared)
        return;

    // Leaked on purpose, see GFxFunctionHandler.
    static ClickHandler* s_pHandler = new ClickHandler();
    // Tried again until the menu has the function.
    m_prepared = acMovie.ReplaceFunction(kSelectionClick, kOriginalSelectionClick, s_pHandler, this);
    if (m_prepared)
    {
        spdlog::info("[PartyDialogue] Party overlay is up, option text size {}, aligned {}", m_optionSize, m_optionAlign);
    }
    else if (!m_warnedAboutClicks)
    {
        m_warnedAboutClicks = true;
        spdlog::warn("[PartyDialogue] Couldn't take over the dialogue menu's clicks yet: until then the list closes when a player votes");
    }
}

void PartyDialogueOverlay::ReadOptionFormat(const DialogueMovie& acMovie) noexcept
{
    if (!acMovie.InvokeInto(kFormat, kGetFormat))
        return;

    m_optionSize = acMovie.GetFloat(kFormatSize);
    m_optionAlign = acMovie.GetText(kFormatAlign);
}

void PartyDialogueOverlay::ShowPick(const DialogueMovie& acMovie, const bool aListShown) noexcept
{
    // A pick waits for its list.
    if (m_state.Picked != m_shownPick && (m_state.Picked < 0 || aListShown))
    {
        if (m_state.Picked >= 0)
            acMovie.Invoke(kListSelectTopic, static_cast<double>(m_state.Picked));
        else
            acMovie.Invoke(kListUpdate); // Gives the options their own colours back.
        m_shownPick = m_state.Picked;
    }

    if (m_shownPick < 0)
        return;

    // Every update: the menu sets the colours again whenever it redraws the list.
    ForEachEntry(
        acMovie, [this](const double aIndex) { return FindTopicAt(aIndex); },
        [this, &acMovie](const char* apEntry, const int32_t aTopic)
        {
            acMovie.SetNumber(Path(apEntry, "textField.textColor"), aTopic == m_shownPick ? kGold : kDim);
            return true;
        });
}

void PartyDialogueOverlay::TrackLocalPlayer(const DialogueMovie& acMovie, const bool aListShown) noexcept
{
    const int32_t cHover = aListShown ? ReadSelectedTopic(acMovie) : -1;
    if (cHover != m_hover)
    {
        m_hover = cHover;
        m_listener.OnHover(cHover);
        MarkActive();
    }

    const double cMouseX = acMovie.GetNumber("_root._xmouse").value_or(0.0);
    const double cMouseY = acMovie.GetNumber("_root._ymouse").value_or(0.0);
    if (cMouseX != m_mouseX || cMouseY != m_mouseY)
    {
        m_mouseX = cMouseX;
        m_mouseY = cMouseY;
        MarkActive();
    }

    if (!m_idle && Clock::now() - m_activeAt > kIdleAfter)
    {
        m_idle = true;
        m_listener.OnIdle(true);
    }
}

void PartyDialogueOverlay::MarkActive() noexcept
{
    m_activeAt = Clock::now();
    if (!m_idle)
        return;

    m_idle = false;
    m_listener.OnIdle(false);
}

int32_t PartyDialogueOverlay::FindTopicAt(const double aListIndex) const noexcept
{
    return aListIndex >= 0.0 && aListIndex < static_cast<double>(m_state.Topics.size()) ? static_cast<int32_t>(m_state.Topics[static_cast<size_t>(aListIndex)]) : -1;
}

int32_t PartyDialogueOverlay::ReadSelectedTopic(const DialogueMovie& acMovie) const noexcept
{
    // The option's own index, in case a menu puts its options in another order.
    if (const auto cTopic = acMovie.GetNumber(kSelectedTopic))
    {
        const bool cKnown = std::any_of(m_state.Topics.begin(), m_state.Topics.end(), [&cTopic](const uint32_t aIndex) { return *cTopic == static_cast<double>(aIndex); });
        return cKnown ? static_cast<int32_t>(*cTopic) : -1;
    }

    return FindTopicAt(acMovie.GetNumber(kListSelected).value_or(-1.0));
}

void PartyDialogueOverlay::OnMenuClick(const GFxFunctionHandler::Params& acParams) noexcept
{
    const DialogueMovie cMovie(acParams.pMovieView);
    const bool cOnList = cMovie.GetNumber(kMenuState) == static_cast<double>(kTopicListShown);
    MarkActive();

    // The pick shows: nothing to click until it plays.
    if (m_state.Picked >= 0)
        return;

    // A vote doesn't play the option's animation: the list stays up with the names, and another click takes it back.
    if (const int32_t cTopic = cOnList && m_state.Voting ? ReadSelectedTopic(cMovie) : -1; cTopic >= 0)
    {
        m_listener.OnVoteClick(static_cast<uint32_t>(cTopic));
        // onItemSelect clears bAllowProgress after this; the timer sets it again, so the menu takes another click.
        GameDialogueMenu::SetClickDelay(acParams.pMovieView, GameDialogueMenu::kLineClickDelay);
        cMovie.Invoke(kStartProgressTimer);
        return;
    }

    // Some menus pass the click along (Vel'dun's: whether it was the mouse).
    cMovie.Invoke(kOriginalSelectionClick, acParams.pArgs, acParams.ArgCount);

    // A member's click on the only option: as after a vote click, the timer lets them click again, here to ask to skip the
    // line it plays. Otherwise only the leader's NotifyVoiceReady for that line lets them, and in the playtests a member
    // who picked the only option could never skip its line. The leader's game still only skips once its own menu allows it.
    const bool cIsMember = std::any_of(m_state.Players.begin(), m_state.Players.end(), [](const Player& acPlayer) { return acPlayer.IsSelf && !acPlayer.IsLeader; });
    if (cOnList && cIsMember)
    {
        GameDialogueMenu::SetClickDelay(acParams.pMovieView, GameDialogueMenu::kLineClickDelay);
        cMovie.Invoke(kStartProgressTimer);
    }
}

void PartyDialogueOverlay::Play(void* apMovieView, const uint32_t aTopicIndex) noexcept
{
    if (!m_hasState || !apMovieView || apMovieView != m_pMovieView)
        return;

    m_state.Picked = -1;
    m_state.Voting = false;
    m_shownPick = -1;
    m_pendingPlay = aTopicIndex;
    PlayPending(DialogueMovie(apMovieView));
}

void PartyDialogueOverlay::PlayPending(const DialogueMovie& acMovie) noexcept
{
    if (!m_pendingPlay)
        return;

    // The leader can click while this menu's list still slides in. Dropping the pick then left the list up during the
    // next line, and the player's next click went to it.
    const int32_t cState = static_cast<int32_t>(acMovie.GetNumber(kMenuState).value_or(-1.0));
    if (cState == kTransitioning)
        return;

    const uint32_t cTopicIndex = *std::exchange(m_pendingPlay, std::nullopt);
    if (cState != kTopicListShown)
    {
        // kTopicClicked: the player's own click already did this.
        if (cState != kTopicClicked)
            spdlog::warn("[PartyDialogue] Turn {}: topic {} not played on the menu, its list isn't up (state {})", m_state.TurnSeq, cTopicIndex, cState);
        return;
    }

    acMovie.Invoke(kListSelectTopic, static_cast<double>(cTopicIndex));
    if (const int32_t cSelected = ReadSelectedTopic(acMovie); cSelected != static_cast<int32_t>(cTopicIndex))
    {
        spdlog::warn("[PartyDialogue] Turn {}: topic {} not played on the menu, it selected {}", m_state.TurnSeq, cTopicIndex, cSelected);
        return;
    }

    // What DialogueMenu.onSelectionClick does to the menu, without its TopicClicked call.
    const String cText = acMovie.GetText(Path(kList, "selectedEntry.text"));
    acMovie.SetNumber(kMenuState, kTopicClicked);
    acMovie.Invoke(kHolderPlay, "topicClicked");
    acMovie.SetBool(kCopyVisible, true);
    acMovie.Invoke(kCopySetText, cText.c_str());
    // As the menu's own click places the copy; a list without that clip keeps it where it is.
    if (const auto cMiddleY = acMovie.GetNumber(kListMiddleY))
        acMovie.SetNumber(kCopyTextY, 6.25 - (acMovie.GetNumber(kCopyY).value_or(0.0) - acMovie.GetNumber(kListY).value_or(0.0) - *cMiddleY));
}

void PartyDialogueOverlay::UpdateTags(Frame& aFrame, const bool aListUp, const double aDelta) noexcept
{
    // A player's colour and fade follow them when someone before them leaves.
    Vector<Tag> tags(m_state.Players.size());
    for (size_t i = 0; i < tags.size(); ++i)
    {
        const auto cIt = std::find_if(m_tags.begin(), m_tags.end(), [this, i](const Tag& acTag) { return acTag.Info.Id == m_state.Players[i].Id; });
        if (cIt != m_tags.end())
            tags[i] = *cIt;
        else
            tags[i].Tint = MakeColour<Colour>(kWhite);
    }
    m_tags = std::move(tags);
    const float cDelta = static_cast<float>(std::min(aDelta, 0.1));

    for (size_t i = 0; i < m_tags.size(); ++i)
    {
        Tag& tag = m_tags[i];
        tag.Info = m_state.Players[i];

        // This player's own selection and idling are known here before the leader's snapshot brings them back.
        if (tag.Info.IsSelf)
        {
            tag.Info.Hover = m_hover.value_or(-1);
            tag.Info.IsIdle = m_idle;
        }

        const bool cConfirmed = tag.Info.Vote >= 0;
        tag.Topic = !aListUp ? -1 : cConfirmed ? tag.Info.Vote : tag.Info.Hover;

        // Gold when confirmed, grey when idle (more slowly), white otherwise.
        const bool cToGrey = !cConfirmed && tag.Info.IsIdle;
        const Colour cTarget = MakeColour<Colour>(cConfirmed ? kGold : cToGrey ? kGrey : kWhite);
        const float cStep = std::min(1.f, cDelta * 4.f / (cToGrey ? 1.f : 0.25f));
        tag.Tint.R += (cTarget.R - tag.Tint.R) * cStep;
        tag.Tint.G += (cTarget.G - tag.Tint.G) * cStep;
        tag.Tint.B += (cTarget.B - tag.Tint.B) * cStep;
    }
}

void PartyDialogueOverlay::ReadRows(Frame& aFrame, const DialogueMovie& acMovie, const Transform& acMenu) const noexcept
{
    const auto enter = [&acMovie](const Transform& acParent, const char* apClip)
    {
        return Transform{
            acParent.X + acMovie.GetFloat(Path(apClip, "_x")) * acParent.ScaleX, acParent.Y + acMovie.GetFloat(Path(apClip, "_y")) * acParent.ScaleY,
            acParent.ScaleX * acMovie.GetFloat(Path(apClip, "_xscale"), 100.f) / 100.f, acParent.ScaleY * acMovie.GetFloat(Path(apClip, "_yscale"), 100.f) / 100.f};
    };
    const Transform cList = enter(enter(acMenu, kHolder), kList);

    ForEachEntry(
        acMovie, [this](const double aIndex) { return FindTopicAt(aIndex); },
        [&](const char* apEntry, const int32_t aTopic)
        {
            if (std::none_of(m_tags.begin(), m_tags.end(), [aTopic](const Tag& acTag) { return acTag.Topic == aTopic; }))
                return true;

            const Transform cEntry = enter(cList, apEntry);
            const Path cField(apEntry, "textField");
            const float cX = acMovie.GetFloat(Path(cField, "_x"));
            const float cWidth = acMovie.GetFloat(Path(cField, "_width"));
            const float cTextWidth = acMovie.GetFloat(Path(cField, "textWidth"));
            const auto cNumLines = acMovie.GetNumber(Path(cField, "numLines"));
            const float cLines = std::max(1.f, cNumLines ? static_cast<float>(*cNumLines) : acMovie.GetFloat(Path(cField, "bottomScroll"), 1.f));

            float textLeft = cX + kFieldMargin;
            if (m_optionAlign == "center")
                textLeft = cX + (cWidth - cTextWidth) / 2.f;
            else if (m_optionAlign == "right")
                textLeft = cX + cWidth - cTextWidth - kFieldMargin;

            const float cCentreY = acMovie.GetFloat(Path(cField, "_y")) + kFieldMargin + acMovie.GetFloat(Path(cField, "textHeight")) / cLines / 2.f;
            aFrame.Rows.push_back({aTopic, cEntry.X + (textLeft + cTextWidth + kNamesAfterText) * cEntry.ScaleX, cEntry.Y + cCentreY * cEntry.ScaleY});
            return true;
        });
}

void PartyDialogueOverlay::ReadSkipLine(Frame& aFrame, const DialogueMovie& acMovie, const Transform& acMenu, const int32_t aMenuState) const noexcept
{
    if (m_state.Players.size() < 2 || (aMenuState != kShowGreeting && aMenuState != kTopicClicked))
        return;

    // The menu empties its subtitle to a space.
    if (!m_state.LineUp && acMovie.GetText(Path(kSubtitle, "text")).size() <= 1)
        return;

    SkipLine& skip = aFrame.Skip;
    skip.Shown = true;
    skip.CentreX = acMenu.X + (acMovie.GetFloat(Path(kSubtitle, "_x")) + acMovie.GetFloat(Path(kSubtitle, "_width")) / 2.f) * acMenu.ScaleX;
    skip.Top = acMenu.Y + (acMovie.GetFloat(Path(kSubtitle, "_y")) + acMovie.GetFloat(Path(kSubtitle, "textHeight")) + kSkipUnderSubtitle) * acMenu.ScaleY;
    skip.Count = m_state.SkipCount;
    skip.Total = static_cast<uint32_t>(m_state.Players.size());
    skip.Asked = m_state.SelfSkipped;

    // The button that skips: a click on PC, the confirm button on a gamepad (3 and 5 are PlayStation's).
    const int32_t cPlatform = static_cast<int32_t>(acMovie.GetNumber(kPlatform).value_or(0.0));
    skip.Icon = cPlatform == 0 ? SkipLine::Button::kMouse : cPlatform == 3 || cPlatform == 5 ? SkipLine::Button::kPlayStation : SkipLine::Button::kXbox;
}

void PartyDialogueOverlay::OnDraw() noexcept
{
    Frame frame;
    {
        std::scoped_lock lock(m_frameMutex);
        if (Clock::now() - m_frame.UpdatedAt > kFrameLifetime)
            return;
        frame = m_frame;
    }

    const float cWidth = frame.Visible.Right - frame.Visible.Left;
    const float cHeight = frame.Visible.Bottom - frame.Visible.Top;
    ImDrawList* pDrawList = ImGui::GetForegroundDrawList();
    if (!pDrawList || cWidth <= 0.f || cHeight <= 0.f || frame.MenuAlpha <= 0.f)
        return;

    ImFont* pFont = m_world.ctx().at<ImguiService>().GetNameTagFont();
    const ImVec2 cDisplay = ImGui::GetIO().DisplaySize;
    const Pen cPen{pDrawList, pFont ? pFont : ImGui::GetFont(), frame.Visible, cDisplay.x / cWidth, cDisplay.y / cHeight};

    Vector<PlacedName> placedNames(frame.Tags.size());
    for (size_t i = 0; i < placedNames.size(); ++i)
    {
        const uint32_t cId = frame.Tags[i].Info.Id;
        const auto cIt = std::find_if(m_placedNames.begin(), m_placedNames.end(), [cId](const PlacedName& acName) { return acName.PlayerId == cId; });
        if (cIt != m_placedNames.end())
            placedNames[i] = std::move(*cIt);
        placedNames[i].PlayerId = cId;
    }
    m_placedNames = std::move(placedNames);
    for (const Row& cRow : frame.Rows)
        DrawRow(cPen, frame, cRow);

    // Names on no option fade out where they were.
    const float cFontSize = cPen.FontSize(std::round(frame.OptionSize * kNameSize));
    for (size_t i = 0; i < frame.Tags.size(); ++i)
    {
        const Tag& cTag = frame.Tags[i];
        const PlacedName& cPlaced = m_placedNames[i];
        const float cAlpha = cTag.Fade * frame.ListAlpha;
        if (cTag.Topic >= 0 || cAlpha <= 0.01f || cPlaced.Text.empty())
            continue;
        cPen.Text(cFontSize, cPlaced.Position, WithAlpha(cTag.Tint, cAlpha), cPlaced.Text);
    }

    if (frame.Skip.Shown)
        DrawSkipLine(cPen, frame);
}

// Puts an option's names after its text, in the party's order with the leader and this player first.
void PartyDialogueOverlay::DrawRow(const Pen& acPen, const Frame& acFrame, const Row& acRow) noexcept
{
    const float cFlashSize = std::round(acFrame.OptionSize * kNameSize);
    const float cFontSize = acPen.FontSize(cFlashSize);
    const float cMargin = kFieldMargin * acPen.ScaleX;
    const float cCrownSize = cFlashSize * kCrownSize * acPen.ScaleY;
    const float cCrownWidth = cCrownSize + cFlashSize * kCrownGap * acPen.ScaleX;
    const float cStart = acPen.X(acRow.X);
    const float cRoom = acPen.X(acPen.Visible.Right - kSafeMargin) - cStart;

    // Lower first. Folding keeps confirmed votes longer than the rest.
    const auto rank = [&acFrame](const size_t aTag, const bool aFolding)
    {
        const Player& cPlayer = acFrame.Tags[aTag].Info;
        const size_t cRank = cPlayer.IsLeader ? 0 : cPlayer.IsSelf ? 1 : aFolding && cPlayer.Vote >= 0 ? 2 : 3;
        return cRank * acFrame.Tags.size() + aTag;
    };

    Vector<size_t> shown;
    size_t longest = 0;
    for (size_t i = 0; i < acFrame.Tags.size(); ++i)
    {
        if (acFrame.Tags[i].Topic != acRow.Topic)
            continue;
        shown.push_back(i);
        longest = std::max(longest, CountLetters(acFrame.Tags[i].Info.Name.c_str()));
    }
    std::sort(shown.begin(), shown.end(), [&rank](const size_t aLhs, const size_t aRhs) { return rank(aLhs, false) < rank(aRhs, false); });

    const auto fieldWidth = [&](const std::string& acText)
    {
        return acPen.Measure(cFontSize, acText) + 2.f * cMargin;
    };
    const auto shorten = [&](const size_t aTag, const size_t aLetters)
    {
        return acPen.Shorten(acFrame.Tags[aTag].Info.Name.c_str(), aLetters);
    };

    Vector<size_t> folded;
    float gap = kNameGap * acPen.ScaleX;
    size_t letters = longest;
    const auto fits = [&](const size_t aLetters)
    {
        float width = folded.empty() ? 0.f : gap + fieldWidth(fmt::format("+{}", folded.size()));
        for (size_t i = 0; i < shown.size(); ++i)
            width += (i ? gap : 0.f) + (acFrame.Tags[shown[i]].Info.IsLeader ? cCrownWidth : 0.f) + fieldWidth(shorten(shown[i], aLetters));
        return width <= cRoom;
    };

    // Too wide for the screen: smaller gaps, then shorter names, then the last ones fold into "+N"; one name always shows.
    if (!fits(letters))
    {
        gap = kNarrowNameGap * acPen.ScaleX;
        while (letters > kMinNameLength && !fits(letters))
            --letters;
        while (shown.size() > 1 && !fits(letters))
        {
            const auto cLast = std::max_element(shown.begin(), shown.end(), [&rank](const size_t aLhs, const size_t aRhs) { return rank(aLhs, true) < rank(aRhs, true); });
            folded.push_back(*cLast);
            shown.erase(cLast);
        }
        // With fewer names, the rest may fit longer again.
        while (letters < longest && fits(letters + 1))
            ++letters;
    }

    const float cCentreY = acPen.Y(acRow.CentreY);
    const float cTextY = cCentreY - cFontSize / 2.f;
    float x = cStart;
    for (const size_t cIndex : shown)
    {
        const Tag& cTag = acFrame.Tags[cIndex];
        const float cAlpha = cTag.Fade * acFrame.ListAlpha;
        const ImU32 cColour = WithAlpha(cTag.Tint, cAlpha);
        const bool cVisible = cAlpha > 0.01f;

        if (cTag.Info.IsLeader)
        {
            if (cVisible)
                NameTagService::DrawPartyCrown(acPen.pDrawList, ImVec2(x, cCentreY - cCrownSize / 2.f), cCrownSize, cColour);
            x += cCrownWidth;
        }

        PlacedName& placed = m_placedNames[cIndex];
        placed.Text = shorten(cIndex, letters);
        placed.Position = ImVec2(x + cMargin, cTextY);
        if (cVisible)
            acPen.Text(cFontSize, placed.Position, cColour, placed.Text);
        x += fieldWidth(placed.Text) + gap;
    }

    if (folded.empty())
        return;

    bool anyConfirmed = false;
    float fade = 0.f;
    for (const size_t cIndex : folded)
    {
        const Tag& cTag = acFrame.Tags[cIndex];
        anyConfirmed = anyConfirmed || cTag.Info.Vote >= 0;
        fade = std::max(fade, cTag.Fade);
        // Nothing of it to fade out later.
        m_placedNames[cIndex].Text.clear();
    }
    acPen.Text(cFontSize, ImVec2(x + cMargin, cTextY), WithAlpha(MakeColour<Colour>(anyConfirmed ? kGold : kWhite), fade * acFrame.ListAlpha), fmt::format("+{}", folded.size()));
}

// "Skip", the button's icon on the subtitle's centre line, and how many asked. The button turns gold once this player
// asked; the label and count keep their colour.
void PartyDialogueOverlay::DrawSkipLine(const Pen& acPen, const Frame& acFrame) noexcept
{
    const SkipLine& cSkip = acFrame.Skip;
    const float cFlashSize = std::round(acFrame.OptionSize * kSkipSize);
    const float cFontSize = acPen.FontSize(cFlashSize);
    const float cLineHeight = (cFlashSize * kFlashLineHeight + 2.f * kFieldMargin) * acPen.ScaleY;
    const float cIconSize = cLineHeight * 0.95f;
    const float cGap = (std::round(cFlashSize * 0.45f) + kFieldMargin) * acPen.ScaleX;
    const ImVec2 cCentre(acPen.X(cSkip.CentreX), acPen.Y(cSkip.Top) + cLineHeight / 2.f);

    const std::string cLabel = "Skip";
    const std::string cCount = fmt::format("{}/{}", cSkip.Count, cSkip.Total);
    const ImU32 cTextColour = WithAlpha(MakeColour<Colour>(kWhite), kSkipAlpha * acFrame.MenuAlpha);
    const float cTextY = cCentre.y - cFontSize / 2.f;
    acPen.Text(cFontSize, ImVec2(cCentre.x - cIconSize / 2.f - cGap - acPen.Measure(cFontSize, cLabel), cTextY), cTextColour, cLabel);
    acPen.Text(cFontSize, ImVec2(cCentre.x + cIconSize / 2.f + cGap, cTextY), cTextColour, cCount);

    const Colour cTint = cSkip.Asked ? MakeColour<Colour>(kGold) : Colour{255.f, 255.f, 255.f};
    const float cAlpha = (cSkip.Asked ? 1.f : kSkipAlpha) * acFrame.MenuAlpha;
    if (const ImTextureID cIcon = GetButtonIcon(cSkip.Icon))
    {
        const float cHalf = cIconSize / 2.f;
        acPen.pDrawList->AddImage(
            cIcon, ImVec2(cCentre.x - cHalf, cCentre.y - cHalf), ImVec2(cCentre.x + cHalf, cCentre.y + cHalf), ImVec2(0.f, 0.f), ImVec2(1.f, 1.f), WithAlpha(cTint, cAlpha));
    }
    else
        DrawButton(acPen, cCentre, cIconSize, cSkip.Icon, cTint, cAlpha);
}

ImTextureID PartyDialogueOverlay::GetButtonIcon(const SkipLine::Button aButton) noexcept
{
    auto& icon = m_buttonIcons[static_cast<size_t>(aButton)];
    if (!icon)
    {
        // The names of the game's own button art, which the mod kept.
        constexpr std::array<const char*, static_cast<size_t>(SkipLine::Button::kCount)> kFiles{"Mouse1.png", "360_A.png", "PS3_A.png"};
        const std::filesystem::path cPath = std::filesystem::path("Data/Interface/ImGuiIcons/Icons") / kFiles[static_cast<size_t>(aButton)];
        icon = LoadImageTexture(BGSRenderer::GetDevice(), cPath);
        spdlog::info("[PartyDialogue] Skip button: {}", *icon ? cPath.string() : "drawn by us, no ImGui Icons");
    }

    return icon->Get();
}

void PartyDialogueOverlay::DrawButton(
    const Pen& acPen, const ImVec2& acCentre, const float aSize, const SkipLine::Button aButton, const Colour& acTint, const float aAlpha) noexcept
{
    const auto colour = [&](const uint32_t aRgb, const float aOpacity)
    {
        const Colour cValue = MakeColour<Colour>(aRgb);
        return WithAlpha(Colour{cValue.R * acTint.R / 255.f, cValue.G * acTint.G / 255.f, cValue.B * acTint.B / 255.f}, aOpacity * aAlpha);
    };

    // In a square of 26 units: a dark face with a grey ring just inside its edge.
    const float cUnit = aSize / 26.f;
    ImDrawList* pDrawList = acPen.pDrawList;
    const auto at = [&](const float aX, const float aY)
    {
        return ImVec2(acCentre.x + (aX - 13.f) * cUnit, acCentre.y + (aY - 13.f) * cUnit);
    };
    const auto outline = [&](const float aInset)
    {
        if (aButton != SkipLine::Button::kMouse)
        {
            pDrawList->PathArcTo(acCentre, (13.f - aInset) * cUnit, 0.f, IM_PI * 2.f, 48);
            return;
        }

        // The mouse's left button: its top left corner is the round one.
        const float cFar = 26.f - aInset;
        const float cRound = 12.f - aInset;
        const float cCorner = 6.5f - aInset;
        pDrawList->PathArcTo(at(aInset + cRound, aInset + cRound), cRound * cUnit, IM_PI, IM_PI * 1.5f, 16);
        pDrawList->PathArcTo(at(cFar - cCorner, aInset + cCorner), cCorner * cUnit, IM_PI * 1.5f, IM_PI * 2.f, 12);
        pDrawList->PathArcTo(at(cFar - cCorner, cFar - cCorner), cCorner * cUnit, 0.f, IM_PI * 0.5f, 12);
        pDrawList->PathArcTo(at(aInset + cCorner, cFar - cCorner), cCorner * cUnit, IM_PI * 0.5f, IM_PI, 12);
    };
    outline(0.f);
    pDrawList->PathFillConvex(colour(0x000000, 0.6f));
    outline(2.6f);
    pDrawList->PathStroke(colour(0xA6A8AB, 0.6f), ImDrawFlags_Closed, 1.75f * cUnit);

    // The label, over its own shadow.
    const auto label = [&](const float aShift, const ImU32 aColour)
    {
        const auto quad = [&](const float aTopLeft, const float aTopRight, const float aBottomRight, const float aBottomLeft)
        {
            constexpr float cTop = 6.6f;
            constexpr float cBottom = 19.7f;
            pDrawList->AddQuadFilled(
                at(aTopLeft + aShift, cTop + aShift), at(aTopRight + aShift, cTop + aShift), at(aBottomRight + aShift, cBottom + aShift),
                at(aBottomLeft + aShift, cBottom + aShift), aColour);
        };

        switch (aButton)
        {
        case SkipLine::Button::kMouse:
            // A narrow M of four strokes, and a 1.
            quad(8.9f, 10.5f, 9.6f, 8.f);
            quad(9.2f, 10.7f, 13.1f, 11.8f);
            quad(14.1f, 15.6f, 13.1f, 11.8f);
            quad(14.2f, 15.8f, 16.9f, 15.3f);
            quad(18.7f, 20.4f, 20.4f, 18.7f);
            pDrawList->AddRectFilled(at(17.4f + aShift, 6.6f + aShift), at(18.7f + aShift, 8.1f + aShift), aColour);
            break;
        case SkipLine::Button::kPlayStation:
            pDrawList->AddLine(at(8.f + aShift, 8.f + aShift), at(18.f + aShift, 18.f + aShift), aColour, 1.8f * cUnit);
            pDrawList->AddLine(at(18.f + aShift, 8.f + aShift), at(8.f + aShift, 18.f + aShift), aColour, 1.8f * cUnit);
            break;
        default:
        {
            const float cFont = 15.f * kFontHeightPerEm * cUnit;
            acPen.Text(cFont, ImVec2(acCentre.x - acPen.Measure(cFont, "A") / 2.f + aShift * cUnit, acCentre.y - cFont / 2.f + aShift * cUnit), aColour, "A");
            break;
        }
        }
    };
    label(0.5f, colour(0x000000, 1.f));
    label(0.f, colour(0xBBBDBF, 1.f));
}
