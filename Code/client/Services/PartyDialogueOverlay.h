#pragma once

#include <Interface/Menus/DialogueMovie.h>

#include <d3d11.h>
#include <imgui.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <mutex>

struct World;
struct DialogueSnapshot;

/**
 * @brief The party's layer over the dialogue menu, on the leader's game and in the members' party menu alike.
 *
 * What it shows, drawn with ImGui at the places it reads from the menu's movie:
 * - each player's name next to the option they're on, white; grey after a while without moving; gold once they confirm
 *   (click) it. The leader's name has a crown. When an option's names don't fit before the screen's edge, the gaps
 *   shrink, then the names are shortened (to 5 letters at least), then the last ones fold into "+N" (gold if one of them
 *   confirmed). The leader, this player and confirmed votes are the last to fold.
 * - the pick in gold, the rest dimmed and the names on the other options fading, before it plays
 * - under the subtitle while a line plays: "Skip", the button's icon and how many asked, as in "Skip (M1) 1/3"; the
 *   button turns gold once this player asked
 *
 * It also takes over the menu's click on an option, so that a vote leaves the list up, and tells its listener which
 * option this player is on and whether they went idle.
 *
 * Everything runs on the main thread, except OnDraw: what that one draws is behind m_frameMutex.
 */
struct PartyDialogueOverlay
{
    struct Listener
    {
        virtual ~Listener() = default;

        // The option this player's selection is on (a topic index), or -1 while the list isn't up.
        virtual void OnHover(int32_t aTopicIndex) noexcept = 0;
        // This player hasn't moved or clicked for a while, or does again.
        virtual void OnIdle(bool aIdle) noexcept = 0;
        // A click on an option while State::Voting is set.
        virtual void OnVoteClick(uint32_t aTopicIndex) noexcept = 0;
    };

    struct Player
    {
        uint32_t Id{};
        String Name{};
        // Topic indices, -1 for none.
        int32_t Hover{-1};
        int32_t Vote{-1};
        bool IsIdle{};
        bool IsLeader{};
        bool IsSelf{};
    };

    struct State
    {
        // Two options or more and two players or more: a click is a vote.
        bool Voting{};
        // The topic index the vote picked, shown in gold until it plays, or -1.
        int32_t Picked{-1};
        // A line is playing, whether or not its subtitle shows.
        bool LineUp{};
        uint32_t TurnSeq{};
        // The options' topic indices, in the list's order.
        Vector<uint32_t> Topics{};
        // In the party's order. Empty when nobody else takes part.
        Vector<Player> Players{};
        uint32_t SkipCount{};
        bool SelfSkipped{};
    };

    // What to show for the leader's conversation.
    [[nodiscard]] static State MakeState(World& aWorld, const DialogueSnapshot& acSnapshot, uint32_t aLeaderId, uint32_t aLocalId) noexcept;

    PartyDialogueOverlay(World& aWorld, Listener& aListener) noexcept;
    ~PartyDialogueOverlay() noexcept = default;

    TP_NOCOPYMOVE(PartyDialogueOverlay);

    void SetState(State aState) noexcept;
    [[nodiscard]] bool HasState() const noexcept { return m_hasState; }
    // Every update while apMovieView's menu is up. Does nothing without a state.
    void Update(void* apMovieView, double aDelta) noexcept;
    // Plays an option on the menu as a click would (its animation), if its list is still up, or once it has finished
    // sliding in; the game plays the topic itself.
    void Play(void* apMovieView, uint32_t aTopicIndex) noexcept;
    // The menu is gone, or about to be.
    void Reset() noexcept;

private:
    using Clock = std::chrono::steady_clock;

    struct Colour
    {
        float R{};
        float G{};
        float B{};
    };

    // A clip's place on the stage.
    struct Transform
    {
        float X{};
        float Y{};
        float ScaleX{1.f};
        float ScaleY{1.f};
    };

    struct Tag
    {
        Player Info{};
        // The option the name goes next to, -1 for none.
        int32_t Topic{-1};
        Colour Tint{};
        // 0 to 1, without the list's own alpha.
        float Fade{};
    };

    // An option with names on it: where they start, and the middle of the option's first line.
    struct Row
    {
        int32_t Topic{};
        float X{};
        float CentreY{};
    };

    struct SkipLine
    {
        enum class Button : uint8_t
        {
            kMouse,
            kXbox,
            kPlayStation,

            kCount
        };

        bool Shown{};
        float CentreX{};
        float Top{};
        uint32_t Count{};
        uint32_t Total{};
        bool Asked{};
        Button Icon{};
    };

    // What OnDraw draws, in stage pixels.
    struct Frame
    {
        Clock::time_point UpdatedAt{};
        DialogueMovie::Rect Visible{};
        float OptionSize{};
        float MenuAlpha{};
        float ListAlpha{};
        Vector<Tag> Tags{};
        Vector<Row> Rows{};
        SkipLine Skip{};
    };

    // Where a name was last drawn: it fades out there when its option goes.
    struct PlacedName
    {
        uint32_t PlayerId{};
        ImVec2 Position{};
        std::string Text{};
    };

    struct ClickHandler final : GFxFunctionHandler
    {
        void Call(const Params& acParams) override;
    };

    struct Pen;

    void OnMenuClick(const GFxFunctionHandler::Params& acParams) noexcept;
    void PlayPending(const DialogueMovie& acMovie) noexcept;
    void MarkActive() noexcept;
    // The option the menu's selection is on, or -1.
    [[nodiscard]] int32_t ReadSelectedTopic(const DialogueMovie& acMovie) const noexcept;
    [[nodiscard]] int32_t FindTopicAt(double aListIndex) const noexcept;

    void PrepareMovie(const DialogueMovie& acMovie) noexcept;
    void ReadOptionFormat(const DialogueMovie& acMovie) noexcept;
    void ShowPick(const DialogueMovie& acMovie, bool aListShown) noexcept;
    void TrackLocalPlayer(const DialogueMovie& acMovie, bool aListShown) noexcept;
    void UpdateTags(Frame& aFrame, bool aListUp, double aDelta) noexcept;
    void ReadRows(Frame& aFrame, const DialogueMovie& acMovie, const Transform& acMenu) const noexcept;
    void ReadSkipLine(Frame& aFrame, const DialogueMovie& acMovie, const Transform& acMenu, int32_t aMenuState) const noexcept;

    void OnDraw() noexcept;
    void DrawRow(const Pen& acPen, const Frame& acFrame, const Row& acRow) noexcept;
    void DrawSkipLine(const Pen& acPen, const Frame& acFrame) noexcept;
    // Our own button, in the style of the game's button art.
    static void DrawButton(const Pen& acPen, const ImVec2& acCentre, float aSize, SkipLine::Button aButton, const Colour& acTint, float aAlpha) noexcept;
    // The button from the ImGui Icons mod, or the HUD mod that restyles it. Null if the player has neither.
    [[nodiscard]] ImTextureID GetButtonIcon(SkipLine::Button aButton) noexcept;

    World& m_world;
    Listener& m_listener;

    bool m_hasState{false};
    State m_state{};

    // The menu's movie, and what was set up in it.
    void* m_pMovieView{nullptr};
    bool m_prepared{false};
    bool m_warnedAboutClicks{false};
    // The options' text size and alignment, 0 until read.
    float m_optionSize{0.f};
    String m_optionAlign{};
    // The pick the menu shows, -1 for none.
    int32_t m_shownPick{-1};
    // The option Play still has to play on the menu.
    std::optional<uint32_t> m_pendingPlay{};

    // This player: the option they're on as last reported, and when they last did something.
    std::optional<int32_t> m_hover{};
    double m_mouseX{0.0};
    double m_mouseY{0.0};
    Clock::time_point m_activeAt{};
    bool m_idle{false};

    // By place in State::Players.
    Vector<Tag> m_tags{};

    std::mutex m_frameMutex;
    Frame m_frame{};
    // OnDraw only.
    Vector<PlacedName> m_placedNames{};
    // Empty until looked for, null if there's no file.
    std::array<std::optional<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>>, static_cast<size_t>(SkipLine::Button::kCount)> m_buttonIcons{};

    entt::scoped_connection m_drawConnection;
};
