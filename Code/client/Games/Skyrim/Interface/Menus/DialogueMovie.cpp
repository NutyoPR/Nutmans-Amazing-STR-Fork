#include <Interface/Menus/DialogueMovie.h>

#include <Interface/Menus/DialogueMenu.h>

#include <cmath>

// Confirmed in the 1.7.104 executable with Ghidra; the IDs resolve in the 1.6.1170 Address Library too, where the
// function bodies weren't compared. All are virtual functions of the movie view (vtable 141a2ade8).
//
// GetVariable (83864, 140d49060) and SetVariable (83982, 140d529f0) look the path up in the movie's root environment
// (140d27e80 and 140d2e740), as the invoke in DialogueMenu.cpp does; reading runs getters. Values cross over in
// 140cf3700 (to GFxValue) and 140cf4ee0 (back). Strings and objects come out "managed": the value holds a reference,
// given back with 82270 (140cf6890: value.pObjectInterface, &value, value.value). A function comes out as an object
// and goes back in as a function (140d0d6d0). SetVariable's last argument is the set type, 0 for a plain assignment.
//
// CreateFunction (82225, 140cf45a0) wraps a handler in a function object and references it. A call to that object
// (140cf5ff0, then 140cf63c0) fills Params in the order above and calls the handler's vtable slot 1. The handler's
// reference count is at +8, as in GRefCountImplCore (140cf31e0, 140cf3250).
//
// Invoke with a result (83884, 140d4b070) takes (name, result, args, count) and finds the function like the invoke
// without one (140d26f10, 140d268e0).
//
// GetVisibleFrameRect (83871, 140d498c0; its use checked in LoadMovie, 14116fda0) writes left, top, right and
// bottom to the caller's buffer, in stage pixels: LoadMovie takes a 15 pixel margin off it for the safe area.
namespace
{
using TGetVariable = bool(void* apMovieView, GFxValue* apValue, const char* apPath);
using TSetVariable = bool(void* apMovieView, const char* apPath, const GFxValue& acValue, uint32_t aSetType);
using TCreateFunction = void(void* apMovieView, GFxValue* apFunction, GFxFunctionHandler* apHandler, void* apUserData);
using TInvokeResult = bool(void* apMovieView, const char* apPath, GFxValue* apResult, const GFxValue* apArgs, uint32_t aCount);
using TGetVisibleFrameRect = DialogueMovie::Rect*(void* apMovieView, DialogueMovie::Rect* apRect);

// A value the movie filled in, whose reference is given back.
struct MovieValue
{
    MovieValue() noexcept = default;
    ~MovieValue() noexcept
    {
        if (!(Value.type & GFxValue::kManagedBit))
            return;

        using TRelease = void(void* apObjectInterface, GFxValue* apValue, void* apData);
        POINTER_SKYRIMSE(TRelease, s_release, 82270);
        s_release.Get()(Value.pObjectInterface, &Value, Value.value.pObject);
    }

    TP_NOCOPYMOVE(MovieValue);

    GFxValue Value{};
};

void ReadVariable(void* apMovieView, const char* apPath, MovieValue& aValue) noexcept
{
    POINTER_SKYRIMSE(TGetVariable, s_getVariable, 83864);
    if (apMovieView)
        s_getVariable.Get()(apMovieView, &aValue.Value, apPath);
}

bool WriteVariable(void* apMovieView, const char* apPath, const GFxValue& acValue) noexcept
{
    POINTER_SKYRIMSE(TSetVariable, s_setVariable, 83982);
    return apMovieView && s_setVariable.Get()(apMovieView, apPath, acValue, 0);
}
} // namespace

std::optional<double> DialogueMovie::GetNumber(const char* apPath) const noexcept
{
    MovieValue value;
    ReadVariable(m_pView, apPath, value);
    if (value.Value.GetType() != GFxValue::kNumber || !std::isfinite(value.Value.value.number))
        return std::nullopt;

    return value.Value.value.number;
}

float DialogueMovie::GetFloat(const char* apPath, const float aDefault) const noexcept
{
    return static_cast<float>(GetNumber(apPath).value_or(aDefault));
}

bool DialogueMovie::GetBool(const char* apPath) const noexcept
{
    MovieValue value;
    ReadVariable(m_pView, apPath, value);
    return value.Value.GetType() == GFxValue::kBoolean && value.Value.value.boolean;
}

String DialogueMovie::GetText(const char* apPath) const noexcept
{
    MovieValue value;
    ReadVariable(m_pView, apPath, value);
    if (!value.Value.IsString())
        return {};

    const char* pText = value.Value.GetString();
    return pText ? String(pText) : String();
}

void DialogueMovie::SetNumber(const char* apPath, const double aValue) const noexcept
{
    GFxValue value{};
    value.type = GFxValue::kNumber;
    value.value.number = aValue;
    WriteVariable(m_pView, apPath, value);
}

void DialogueMovie::SetBool(const char* apPath, const bool aValue) const noexcept
{
    GFxValue value{};
    value.type = GFxValue::kBoolean;
    value.value.boolean = aValue;
    WriteVariable(m_pView, apPath, value);
}

bool DialogueMovie::Invoke(const char* apPath, const GFxValue* apArgs, const uint32_t aCount) const noexcept
{
    return GameDialogueMenu::InvokePath(m_pView, apPath, apArgs, aCount);
}

bool DialogueMovie::Invoke(const char* apPath, const char* apText) const noexcept
{
    GFxValue value{};
    value.type = GFxValue::kString;
    value.value.pString = apText;
    return Invoke(apPath, &value, 1);
}

bool DialogueMovie::Invoke(const char* apPath, const double aNumber) const noexcept
{
    GFxValue value{};
    value.type = GFxValue::kNumber;
    value.value.number = aNumber;
    return Invoke(apPath, &value, 1);
}

bool DialogueMovie::InvokeInto(const char* apResultPath, const char* apPath) const noexcept
{
    if (!m_pView)
        return false;

    POINTER_SKYRIMSE(TInvokeResult, s_invoke, 83884);
    MovieValue result;
    return s_invoke.Get()(m_pView, apPath, &result.Value, nullptr, 0) && WriteVariable(m_pView, apResultPath, result.Value);
}

bool DialogueMovie::ReplaceFunction(const char* apPath, const char* apOriginalPath, GFxFunctionHandler* apHandler, void* apUserData) const noexcept
{
    if (!m_pView)
        return false;

    MovieValue replaced;
    ReadVariable(m_pView, apOriginalPath, replaced);
    if (replaced.Value.GetType() == GFxValue::kObject)
        return true;

    MovieValue original;
    ReadVariable(m_pView, apPath, original);
    if (original.Value.GetType() != GFxValue::kObject)
        return false;

    POINTER_SKYRIMSE(TCreateFunction, s_createFunction, 82225);
    MovieValue function;
    s_createFunction.Get()(m_pView, &function.Value, apHandler, apUserData);
    if (function.Value.GetType() != GFxValue::kObject || !WriteVariable(m_pView, apOriginalPath, original.Value))
        return false;
    if (WriteVariable(m_pView, apPath, function.Value))
        return true;

    // The saved original means it's replaced: not this time.
    WriteVariable(m_pView, apOriginalPath, GFxValue{});
    return false;
}

DialogueMovie::Rect DialogueMovie::GetVisibleRect() const noexcept
{
    Rect rect{};
    if (!m_pView)
        return rect;

    POINTER_SKYRIMSE(TGetVisibleFrameRect, s_getVisibleFrameRect, 83871);
    s_getVisibleFrameRect.Get()(m_pView, &rect);
    return rect;
}
