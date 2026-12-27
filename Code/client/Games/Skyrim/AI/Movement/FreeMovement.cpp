#include <AI/Movement/FreeMovement.h>

#include <AI/Movement/PlayerControls.h>
#include <Camera/PlayerCamera.h>
#include <Misc/BSFixedString.h>
#include <NetImmerse/NiNode.h>
#include <PlayerCharacter.h>

#include <atomic>
#include <cmath>

// Checked in the 1.7.104 executable with Ghidra. The IDs resolve in the 1.6.1170 Address Library too, where the function
// bodies weren't compared.
//
// PlayerControls' input handler (42338, 1407ad900) clears the move input (+0x24 sideways, +0x28 forward), lets the player's
// handlers fill it from the frame's input events, then calls 42371 (1407b03c0), which turns it into the player's movement
// flags. MovementHandlerAgentPlayerControls (1407a3fd0) reads the same two floats to move the player. Neither looks at
// whether the controls are locked.
//
// The lock works on the input events. Game.DisablePlayerControls (140a23ee0) clears groups in ControlMap +0x120
// (68545, 140cefaa0; movement is 0x401), and ControlMap (68542, 140cef3b0) then gives the events of the keys in those groups
// an empty name, which MovementHandler (1407b4fb0) ignores. In a menu's input context they get the menu's names instead
// ("Up", "Down"). The input handler itself runs in both cases, also with the dialogue menu open. So the keys are read from the
// raw events here, against the player's own bindings, and the move input is filled in right before 42371.
//
// InputEvent, as 1407b37c0 and 1407b38c0 read it: device +0x8, type +0xC, next +0x10, key code +0x20, and for a button its
// value +0x28 and how long it's held +0x2C, for a stick x +0x28 and y +0x2C.
//
// The movement flags are the low 14 bits of ActorState::flags1 (1406e1490): 0x40 walking, 0x80 running, 0x100 sprinting.
// 42371 picks walking or running from PlayerControls +0x49 on a keyboard, and always running with a gamepad.
//
// Game.SetPlayerAIDriven (40586, 1407559f0) sets bit 3 of the player's byte 0xBEA. STR's PlayerCharacter is 8 bytes shorter
// for 1.6.1170, so the byte is taken from its end there: assumed, not checked.
//
// The camera's state object has its id at +0x18: 0 first person, 9 third person (50796, 1408f8f40, switches to the state at
// PlayerCamera +0x100 unless the id is above 8 already).
namespace
{
constexpr size_t kMoveInput = 0x24;
constexpr size_t kAutoMove = 0x48;
constexpr size_t kRunning = 0x49;
constexpr size_t kGameplayContext = 0x60;
constexpr size_t kPlayerFlags = sizeof(PlayerCharacter) - 6;

constexpr uint32_t kDirectionFlags = 0xF;
constexpr uint32_t kWalkingFlag = 0x40;
constexpr uint32_t kRunningFlag = 0x80;
constexpr uint32_t kSprintingFlag = 0x100;
// ActorState::flags1: sitting, sleeping or riding; bleeding out, dying or dead; knocked down.
constexpr uint32_t kSitSleepMask = 0x3C000;
constexpr uint32_t kLifeStateMask = 0x1E00000;
constexpr uint32_t kKnockStateMask = 0xE000000;

constexpr uint32_t kFirstPersonState = 0;
constexpr uint32_t kThirdPersonState = 9;

// The game moves the player at running speed whenever a gamepad is in use, scaled by how far the stick is pushed. This much of
// it is about walking speed: a guess, to be tuned in game.
constexpr float kGamepadWalk = 0.35f;
constexpr float kStickDeadZone = 0.2f;

enum Device : uint32_t
{
    kKeyboard = 0,
    kGamepad = 2,
};

struct RawInputEvent
{
    static constexpr uint32_t kButton = 0;
    static constexpr uint32_t kThumbstick = 3;

    void* vtable;
    uint32_t Device;
    uint32_t Type;
    const RawInputEvent* pNext;
    const char* pUserEvent;
    uint32_t Key;
    uint32_t pad24;
    float Value;
    float Held;
};
static_assert(offsetof(RawInputEvent, Key) == 0x20);
static_assert(offsetof(RawInputEvent, Held) == 0x2C);

struct KeyMapping
{
    const char* pUserEvent;
    // The modifier key is in the high half.
    uint32_t Key;
    uint32_t unk0C;
    uint32_t Groups;
    uint32_t pad14;
};
static_assert(sizeof(KeyMapping) == 0x18);

using FreeMovement::Area;

std::mutex s_areaLock;
Area s_area;
std::optional<Area> s_near;
std::atomic<bool> s_allowed{false};
std::atomic<bool> s_stickPushed{false};

// Main thread only, as all input is.
float s_moveX = 0.f;
float s_moveY = 0.f;
bool s_controlling = false;
uint8_t s_savedRunning = 0;

TP_THIS_FUNCTION(TUpdateMovementFlags, void, PlayerControls);
TUpdateMovementFlags* RealUpdateMovementFlags = nullptr;

// Calls aFunc(user event, key) for each key the player bound on that device in the gameplay controls.
template <class T> void ForEachBinding(const Device aDevice, T&& aFunc) noexcept
{
    const auto* pControlMap = reinterpret_cast<const uint8_t*>(BSInputEnableManager::Get());
    const auto* pDevices = pControlMap ? *reinterpret_cast<const GameArray<KeyMapping>* const*>(pControlMap + kGameplayContext) : nullptr;
    if (!pDevices || !pDevices[aDevice].data)
        return;

    const GameArray<KeyMapping>& cMappings = pDevices[aDevice];
    for (uint32_t i = 0; i < cMappings.length; ++i)
    {
        const uint32_t cKey = cMappings.data[i].Key & 0xFFFF;
        // 0xFF is an unbound key.
        if (cMappings.data[i].pUserEvent && cKey != 0xFF)
            aFunc(cMappings.data[i].pUserEvent, cKey);
    }
}

// Which way a user event walks, x to the right and y forward. False if it's no walking key.
bool GetDirection(const char* apUserEvent, float& aX, float& aY) noexcept
{
    aX = aY = 0.f;
    if (std::strcmp(apUserEvent, "Forward") == 0)
        aY = 1.f;
    else if (std::strcmp(apUserEvent, "Back") == 0)
        aY = -1.f;
    else if (std::strcmp(apUserEvent, "Strafe Left") == 0)
        aX = -1.f;
    else if (std::strcmp(apUserEvent, "Strafe Right") == 0)
        aX = 1.f;
    else
        return false;
    return true;
}

bool IsKeyDown(const int aVirtualKey) noexcept
{
    return (GetAsyncKeyState(aVirtualKey) & 0x8000) != 0;
}

bool IsScanCodeDown(const uint32_t aScanCode) noexcept
{
    // DirectInput codes: the ones from 0x80 on are the extended keys, 0xE0 and the low 7 bits.
    const UINT cScan = aScanCode & 0x80 ? 0xE000 | (aScanCode & 0x7F) : aScanCode;
    const UINT cKey = MapVirtualKeyW(cScan, MAPVK_VSC_TO_VK_EX);
    return cKey != 0 && IsKeyDown(static_cast<int>(cKey));
}

uint32_t GetCameraState() noexcept
{
    // PlayerCamera redeclares TESCamera's members at the wrong offsets, go through the base on purpose.
    const auto* pCamera = static_cast<const TESCamera*>(PlayerCamera::Get());
    if (!pCamera || !pCamera->state)
        return UINT32_MAX;
    return *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(pCamera->state) + 0x18);
}

// The way "forward" goes: where the camera looks, on the ground. The same reading as VoiceService's.
void GetForward(const PlayerCharacter* apPlayer, float& aX, float& aY) noexcept
{
    aX = std::sin(apPlayer->rotation.z);
    aY = std::cos(apPlayer->rotation.z);

    const auto* pCamera = static_cast<const TESCamera*>(PlayerCamera::Get());
    if (!pCamera || !pCamera->cameraNode)
        return;

    const float cX = pCamera->cameraNode->worldRotate[0][1];
    const float cY = pCamera->cameraNode->worldRotate[1][1];
    const float cLength = std::sqrt(cX * cX + cY * cY);
    if (std::isfinite(cLength) && cLength > 0.01f)
    {
        aX = cX / cLength;
        aY = cY / cLength;
    }
}

// Takes the part of a direction that leads out of the area off it. Along the edge it still goes. Returns whether there was any.
bool RemoveOutward(const PlayerCharacter* apPlayer, const Area& acArea, float& aWorldX, float& aWorldY) noexcept
{
    const float cOutX = apPlayer->position.x - acArea.X;
    const float cOutY = apPlayer->position.y - acArea.Y;
    const float cDistance = std::sqrt(cOutX * cOutX + cOutY * cOutY);
    if (cDistance < acArea.Radius || cDistance < 1.f)
        return false;

    const float cOutward = (aWorldX * cOutX + aWorldY * cOutY) / cDistance;
    if (cOutward <= 0.001f)
        return false;

    aWorldX -= cOutward * cOutX / cDistance;
    aWorldY -= cOutward * cOutY / cDistance;
    return true;
}

void KeepInside(const PlayerCharacter* apPlayer, float& aMoveX, float& aMoveY) noexcept
{
    Area area;
    std::optional<Area> nearArea;
    {
        std::scoped_lock lock(s_areaLock);
        area = s_area;
        nearArea = s_near;
    }

    float forwardX, forwardY;
    GetForward(apPlayer, forwardX, forwardY);

    float worldX = forwardX * aMoveY + forwardY * aMoveX;
    float worldY = forwardY * aMoveY - forwardX * aMoveX;
    bool changed = RemoveOutward(apPlayer, area, worldX, worldY);
    if (nearArea && RemoveOutward(apPlayer, *nearArea, worldX, worldY))
    {
        changed = true;
        // Along the edge of one leads out of the other: a corner.
        if (RemoveOutward(apPlayer, area, worldX, worldY))
            worldX = worldY = 0.f;
    }
    if (!changed)
        return;

    aMoveX = worldX * forwardY - worldY * forwardX;
    aMoveY = worldX * forwardX + worldY * forwardY;

    // Nearly straight out: stand still rather than creep along the edge.
    if (aMoveX * aMoveX + aMoveY * aMoveY < 0.04f)
        aMoveX = aMoveY = 0.f;
}

void TP_MAKE_THISCALL(HookUpdateMovementFlags, PlayerControls)
{
    auto* pControls = reinterpret_cast<uint8_t*>(apThis);
    PlayerCharacter* pPlayer = PlayerCharacter::Get();

    if (!s_allowed || !pPlayer)
    {
        if (std::exchange(s_controlling, false))
            pControls[kRunning] = s_savedRunning;
        return TiltedPhoques::ThisCall(RealUpdateMovementFlags, apThis);
    }

    if (!std::exchange(s_controlling, true))
        s_savedRunning = pControls[kRunning];
    pControls[kRunning] = 0;
    pControls[kAutoMove] = 0;

    float moveX = s_moveX;
    float moveY = s_moveY;
    KeepInside(pPlayer, moveX, moveY);

    auto* pMove = reinterpret_cast<float*>(pControls + kMoveInput);
    pMove[0] = moveX;
    pMove[1] = moveY;

    TiltedPhoques::ThisCall(RealUpdateMovementFlags, apThis);

    uint32_t& flags = pPlayer->actorState.flags1;
    flags &= ~(kRunningFlag | kSprintingFlag);
    if (flags & kDirectionFlags)
        flags |= kWalkingFlag;
}
} // namespace

namespace FreeMovement
{
bool IsPlayerAIDriven() noexcept
{
    const auto* pPlayer = reinterpret_cast<const uint8_t*>(PlayerCharacter::Get());
    return pPlayer && (pPlayer[kPlayerFlags] & 0x8) != 0;
}

bool CanPlayerWalk() noexcept
{
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    if (!pPlayer || !pPlayer->GetNiNode())
        return false;

    if (const uint32_t cState = GetCameraState(); cState != kFirstPersonState && cState != kThirdPersonState)
        return false;

    return !IsPlayerPosed();
}

bool IsPlayerPosed() noexcept
{
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    if (!pPlayer)
        return false;

    if ((pPlayer->actorState.flags1 & (kSitSleepMask | kLifeStateMask | kKnockStateMask)) != 0)
        return true;

    // Leaked on purpose: static BSFixedStrings would be released after the game's string cache at exit.
    static BSFixedString* s_pAnimationDriven = new BSFixedString("bAnimationDriven");
    static BSFixedString* s_pIdlePlaying = new BSFixedString("bIdlePlaying");
    for (BSFixedString* pName : {s_pAnimationDriven, s_pIdlePlaying})
    {
        bool isSet = false;
        if (pPlayer->animationGraphHolder.GetVariableBool(pName, &isSet) && isSet)
            return true;
    }
    return false;
}

bool IsMoveKeyHeld() noexcept
{
    if (!s_allowed)
        return false;
    if (s_stickPushed)
        return true;

    bool isHeld = false;
    ForEachBinding(
        kKeyboard,
        [&isHeld](const char* apUserEvent, const uint32_t aKey)
        {
            float x, y;
            isHeld = isHeld || (GetDirection(apUserEvent, x, y) && IsScanCodeDown(aKey));
        });

    // The arrow keys still pick from the list, also while walking.
    return isHeld && !IsKeyDown(VK_UP) && !IsKeyDown(VK_DOWN) && !IsKeyDown(VK_LEFT) && !IsKeyDown(VK_RIGHT);
}

void OnInput(const InputEvent* apEvents) noexcept
{
    s_moveX = s_moveY = 0.f;
    if (!s_allowed)
    {
        s_stickPushed = false;
        return;
    }

    float stickX = 0.f;
    float stickY = 0.f;
    for (const auto* pEvent = reinterpret_cast<const RawInputEvent*>(apEvents); pEvent; pEvent = pEvent->pNext)
    {
        if (pEvent->Device == kKeyboard && pEvent->Type == RawInputEvent::kButton && pEvent->Value != 0.f)
        {
            ForEachBinding(
                kKeyboard,
                [pEvent](const char* apUserEvent, const uint32_t aKey)
                {
                    float x, y;
                    if (aKey == pEvent->Key && GetDirection(apUserEvent, x, y))
                    {
                        s_moveX += x;
                        s_moveY += y;
                    }
                });
        }
        else if (pEvent->Device == kGamepad && pEvent->Type == RawInputEvent::kThumbstick)
        {
            ForEachBinding(
                kGamepad,
                [&](const char* apUserEvent, const uint32_t aKey)
                {
                    if (aKey == pEvent->Key && std::strcmp(apUserEvent, "Move") == 0)
                    {
                        stickX = pEvent->Value;
                        stickY = pEvent->Held;
                    }
                });
        }
    }

    const float cPush = std::sqrt(stickX * stickX + stickY * stickY);
    s_stickPushed = cPush > kStickDeadZone;
    if (s_stickPushed)
    {
        s_moveX = stickX / cPush * kGamepadWalk;
        s_moveY = stickY / cPush * kGamepadWalk;
    }
}

void Allow(const Area& acArea, const std::optional<Area>& acNear) noexcept
{
    {
        std::scoped_lock lock(s_areaLock);
        s_area = acArea;
        s_near = acNear;
    }
    s_allowed = true;
}

void Disallow() noexcept
{
    s_allowed = false;
}
} // namespace FreeMovement

static TiltedPhoques::Initializer s_freeMovementInit(
    []()
    {
        POINTER_SKYRIMSE(TUpdateMovementFlags, s_updateMovementFlags, 42371);
        RealUpdateMovementFlags = s_updateMovementFlags.Get();
        TP_HOOK(&RealUpdateMovementFlags, HookUpdateMovementFlags);
    });
