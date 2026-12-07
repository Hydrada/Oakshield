#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"

/**
 * Single source of truth for Fable II PC Keyboard/Mouse (default) and Gamepad
 * input bindings and prompt labels. Shared by PumpInput, AlbionModHost text
 * resolution, AlbionBitmapFont inline markup rendering, and AlbionOverlayWidget.
 */
enum class EAlbionInputAction : uint8
{
    ConfirmInteract_A,
    MagicCancel_B,
    Melee_X,
    RangedAim_Y,
    LeftBumper_LB,
    RightBumper_RB,
    LeftTrigger_LT,
    RightTrigger_RT,
    Pause_Start,
    ExpressionWheel_Back,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    CameraReset_RSClick,
    Sprint,
    Walk,
    MouseLookToggle,
    ToggleHelp
};

class FAlbionInputBindings
{
public:
    // Default to PC Keyboard & Mouse; switches to gamepad prompts only while
    // active gamepad input is received, and switches right back on any KBM input.
    static bool IsGamepadActive()
    {
        return bGamepadActive;
    }

    static void SetGamepadActive(bool bInGamepad)
    {
        bGamepadActive = bInGamepad;
    }

    static bool HasAnyKeyboardMouseInput(const APlayerController* PC, float MouseDX, float MouseDY)
    {
        if (!PC) return false;
        if (FMath::Abs(MouseDX) > 0.5f || FMath::Abs(MouseDY) > 0.5f) return true;
        static const FKey KbmProbeKeys[] = {
            EKeys::W, EKeys::A, EKeys::S, EKeys::D,
            EKeys::E, EKeys::SpaceBar, EKeys::Enter, EKeys::LeftShift,
            EKeys::C, EKeys::F, EKeys::R, EKeys::Q, EKeys::T, EKeys::Z, EKeys::V, EKeys::M, EKeys::H,
            EKeys::Escape, EKeys::Tab, EKeys::BackSpace,
            EKeys::LeftControl, EKeys::RightControl, EKeys::LeftAlt, EKeys::RightAlt,
            EKeys::PageUp, EKeys::PageDown,
            EKeys::Up, EKeys::Down, EKeys::Left, EKeys::Right,
            EKeys::F1, EKeys::F2, EKeys::F3, EKeys::F4,
            EKeys::LeftMouseButton, EKeys::RightMouseButton, EKeys::MiddleMouseButton,
            EKeys::MouseScrollUp, EKeys::MouseScrollDown, EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five,
            EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour, EKeys::NumPadFive
        };
        for (const FKey& K : KbmProbeKeys)
        {
            if (PC->IsInputKeyDown(K)) return true;
        }
        return false;
    }

    static bool HasAnyGamepadInput(const APlayerController* PC)
    {
        if (!PC) return false;
        if (FMath::Abs(PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftX)) > 0.25f ||
            FMath::Abs(PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftY)) > 0.25f ||
            FMath::Abs(PC->GetInputAnalogKeyState(EKeys::Gamepad_RightX)) > 0.25f ||
            FMath::Abs(PC->GetInputAnalogKeyState(EKeys::Gamepad_RightY)) > 0.25f ||
            PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftTriggerAxis) > 0.2f ||
            PC->GetInputAnalogKeyState(EKeys::Gamepad_RightTriggerAxis) > 0.2f)
        {
            return true;
        }
        static const FKey PadProbeKeys[] = {
            EKeys::Gamepad_FaceButton_Bottom, EKeys::Gamepad_FaceButton_Right,
            EKeys::Gamepad_FaceButton_Left, EKeys::Gamepad_FaceButton_Top,
            EKeys::Gamepad_LeftShoulder, EKeys::Gamepad_RightShoulder,
            EKeys::Gamepad_Special_Right, EKeys::Gamepad_Special_Left,
            EKeys::Gamepad_DPad_Up, EKeys::Gamepad_DPad_Down,
            EKeys::Gamepad_DPad_Left, EKeys::Gamepad_DPad_Right,
            EKeys::Gamepad_RightThumbstick
        };
        for (const FKey& K : PadProbeKeys)
        {
            if (PC->IsInputKeyDown(K)) return true;
        }
        return false;
    }

    static const TCHAR* GetActionPromptLabel(EAlbionInputAction Action, bool bUseGamepad = IsGamepadActive())
    {
        if (bUseGamepad)
        {
            switch (Action)
            {
            case EAlbionInputAction::ConfirmInteract_A:    return TEXT("[A]");
            case EAlbionInputAction::MagicCancel_B:        return TEXT("[B]");
            case EAlbionInputAction::Melee_X:              return TEXT("[X]");
            case EAlbionInputAction::RangedAim_Y:          return TEXT("[Y]");
            case EAlbionInputAction::LeftBumper_LB:        return TEXT("[LB]");
            case EAlbionInputAction::RightBumper_RB:       return TEXT("[RB]");
            case EAlbionInputAction::LeftTrigger_LT:       return TEXT("[LT]");
            case EAlbionInputAction::RightTrigger_RT:      return TEXT("[RT]");
            case EAlbionInputAction::Pause_Start:          return TEXT("[Start]");
            case EAlbionInputAction::ExpressionWheel_Back: return TEXT("[Back]");
            case EAlbionInputAction::DpadUp:               return TEXT("[D-Pad Up]");
            case EAlbionInputAction::DpadDown:             return TEXT("[D-Pad Down]");
            case EAlbionInputAction::DpadLeft:             return TEXT("[D-Pad Left]");
            case EAlbionInputAction::DpadRight:            return TEXT("[D-Pad Right]");
            case EAlbionInputAction::CameraReset_RSClick:  return TEXT("[RS]");
            default: return TEXT("");
            }
        }
        switch (Action)
        {
        case EAlbionInputAction::ConfirmInteract_A:    return TEXT("[E]");
        case EAlbionInputAction::MagicCancel_B:        return TEXT("[C]");
        case EAlbionInputAction::Melee_X:              return TEXT("[LMB]");
        case EAlbionInputAction::RangedAim_Y:          return TEXT("[R]");
        case EAlbionInputAction::LeftBumper_LB:        return TEXT("[Z]");
        case EAlbionInputAction::RightBumper_RB:       return TEXT("[PgDn]");
        case EAlbionInputAction::LeftTrigger_LT:       return TEXT("[Space]");
        case EAlbionInputAction::RightTrigger_RT:      return TEXT("[Shift]");
        case EAlbionInputAction::Pause_Start:          return TEXT("[Esc]");
        case EAlbionInputAction::ExpressionWheel_Back: return TEXT("[Q]");
        case EAlbionInputAction::DpadUp:               return TEXT("[Up]");
        case EAlbionInputAction::DpadDown:             return TEXT("[Down]");
        case EAlbionInputAction::DpadLeft:             return TEXT("[Left]");
        case EAlbionInputAction::DpadRight:            return TEXT("[Right]");
        case EAlbionInputAction::CameraReset_RSClick:  return TEXT("[V]");
        default: return TEXT("");
        }
    }

    /**
     * Resolves any Fable II controller markup tag name (without angle brackets,
     * e.g. "a_img", "rightbutton.img", "back.img") to the active binding label.
     * Returns false for non-controller tags (e.g. "gold_img", "star-1.img", "good_img").
     */
    static bool ResolveControllerTag(const FString& TagNameNoBrackets, FString& OutLabel, bool bUseGamepad = IsGamepadActive())
    {
        struct FTagBinding
        {
            const TCHAR* Tag;
            const TCHAR* PcLabel;
            const TCHAR* PadLabel;
        };
        static const FTagBinding Table[] = {
            { TEXT("a_img"),           TEXT("[E]"),           TEXT("[A]") },
            { TEXT("b_img"),           TEXT("[C]"),           TEXT("[B]") },
            { TEXT("x_img"),           TEXT("[LMB]"),         TEXT("[X]") },
            { TEXT("y_img"),           TEXT("[R]"),           TEXT("[Y]") },
            { TEXT("start.img"),       TEXT("[Esc]"),         TEXT("[Start]") },
            { TEXT("back.img"),        TEXT("[Q]"),           TEXT("[Back]") },
            { TEXT("dpad.img"),        TEXT("[Arrows]"),      TEXT("[D-Pad]") },
            { TEXT("left.img"),        TEXT("[WASD]"),        TEXT("[Left Stick]") },
            { TEXT("leftup.img"),      TEXT("[W]"),           TEXT("[LS Up]") },
            { TEXT("leftdown.img"),    TEXT("[S]"),           TEXT("[LS Down]") },
            { TEXT("leftleft.img"),    TEXT("[A]"),           TEXT("[LS Left]") },
            { TEXT("leftright.img"),   TEXT("[D]"),           TEXT("[LS Right]") },
            { TEXT("right.img"),       TEXT("[Mouse]"),       TEXT("[Right Stick]") },
            { TEXT("rightup.img"),     TEXT("[Mouse Up]"),    TEXT("[RS Up]") },
            { TEXT("rightdown.img"),   TEXT("[Mouse Down]"),  TEXT("[RS Down]") },
            { TEXT("rightleft.img"),   TEXT("[Mouse Left]"),  TEXT("[RS Left]") },
            { TEXT("rightright.img"),  TEXT("[Mouse Right]"), TEXT("[RS Right]") },
            { TEXT("leftbutton.img"),  TEXT("[Z]"),           TEXT("[LB]") },
            { TEXT("rightbutton.img"), TEXT("[Q]"),           TEXT("[Back]") }, // stock "RB" = Expression Wheel; the host opens it with Q / pad Back
            { TEXT("lefttrigger.img"), TEXT("[Space]"),         TEXT("[LT]") },
            { TEXT("righttrigger.img"),TEXT("[Shift]"),        TEXT("[RT]") },
        };
        for (const FTagBinding& Entry : Table)
        {
            if (TagNameNoBrackets.Equals(Entry.Tag, ESearchCase::IgnoreCase))
            {
                OutLabel = bUseGamepad ? Entry.PadLabel : Entry.PcLabel;
                return true;
            }
        }
        return false;
    }

    static FString BuildControlsHelpText()
    {
        return TEXT("FABLE II PC CONTROLS (H to toggle)\n")
               TEXT("WASD: Move | RMB + move: Sprint | Alt: Walk\n")
               TEXT("Mouse: Look | V: Reset Camera | Space: Target Lock\n")
               TEXT("Tab: Interact | E / Enter: Confirm in menus\n")
               TEXT("LMB: Melee | E / R: Ranged | C: Will / Cancel\n")
               TEXT("1-5: Hold to charge assigned Will spell | Shift: Spell Selector / Collect XP\n")
               TEXT("Q: Expression Wheel | F1-F4 / Arrows: Quick Slots\n")
               TEXT("Esc: Pause / Back | M: Map | Z / PgDn: Book Tabs");
    }

private:
    static inline bool bGamepadActive = false;
};
