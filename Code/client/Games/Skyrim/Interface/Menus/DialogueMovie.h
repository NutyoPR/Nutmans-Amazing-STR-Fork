#pragma once

#include <Interface/IMenu.h>

#include <optional>

// An ActionScript function implemented here. The movie's garbage collector holds references to it, so make it a leaked
// static: it must outlive every movie it's put into. Layout from CommonLibSSE (GFxFunctionHandler), see the .cpp.
struct GFxFunctionHandler : GRefCountImpl
{
    struct Params
    {
        GFxValue* pResult;       // 00
        void* pMovieView;        // 08
        GFxValue* pThis;         // 10
        GFxValue* pArgsWithThis; // 18
        GFxValue* pArgs;         // 20
        uint32_t ArgCount;       // 28
        void* pUserData;         // 30
    };

    ~GFxFunctionHandler() override = default; // 00

    virtual void Call(const Params& acParams) = 0; // 01
};
static_assert(offsetof(GFxFunctionHandler::Params, pUserData) == 0x30);

/**
 * @brief Reads and changes the variables of a dialogue movie (DialogueMenu.swf) by their ActionScript path, such as
 * "_root.DialogueMenu_mc.eMenuState".
 *
 * A view on a menu's IMenu::uiMovie, made where it's needed and not kept. Main thread only.
 */
struct DialogueMovie
{
    // What the screen shows of the stage, in stage pixels.
    struct Rect
    {
        float Left{};
        float Top{};
        float Right{};
        float Bottom{};
    };

    explicit DialogueMovie(void* apMovieView) noexcept
        : m_pView(apMovieView)
    {
    }

    // Empty if there's no such variable, or it isn't a number.
    [[nodiscard]] std::optional<double> GetNumber(const char* apPath) const noexcept;
    [[nodiscard]] float GetFloat(const char* apPath, float aDefault = 0.f) const noexcept;
    [[nodiscard]] bool GetBool(const char* apPath) const noexcept;
    [[nodiscard]] String GetText(const char* apPath) const noexcept;

    void SetNumber(const char* apPath, double aValue) const noexcept;
    void SetBool(const char* apPath, bool aValue) const noexcept;

    // Calls a function, with "this" the object it's a member of. False if there's no such function.
    bool Invoke(const char* apPath, const GFxValue* apArgs = nullptr, uint32_t aCount = 0) const noexcept;
    bool Invoke(const char* apPath, const char* apText) const noexcept;
    bool Invoke(const char* apPath, double aNumber) const noexcept;
    // Calls a function without arguments and keeps what it returns in the variable apResultPath.
    bool InvokeInto(const char* apResultPath, const char* apPath) const noexcept;

    // Puts apHandler in the place of the function apPath, which stays callable as apOriginalPath. True if it's already
    // replaced. apUserData is handed to the handler.
    bool ReplaceFunction(const char* apPath, const char* apOriginalPath, GFxFunctionHandler* apHandler, void* apUserData) const noexcept;

    [[nodiscard]] Rect GetVisibleRect() const noexcept;

private:
    void* m_pView;
};
