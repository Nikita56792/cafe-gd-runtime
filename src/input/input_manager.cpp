#include "input_manager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <sstream>

#ifdef __WIIU__
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#endif

namespace {

float applyDeadzone(float v, float deadzone) {
    if (std::fabs(v) < deadzone) return 0.0f;
    const float sign = (v < 0.0f) ? -1.0f : 1.0f;
    const float mag = (std::fabs(v) - deadzone) / (1.0f - deadzone);
    return sign * std::clamp(mag, 0.0f, 1.0f);
}

using BA = BindableActionId;

constexpr std::array<const char*, InputManager::kBindableActionCount> kBindableActionNames = {
    "ui_accept",
    "ui_cancel",
    "ui_left",
    "ui_right",
    "ui_up",
    "ui_down",
    "reset",
    "exit game",
    "free look toggle",
};

std::string stripSpaces(std::string value) {
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    }), value.end());
    return value;
}

const char* controllerButtonName(SDL_GameControllerButton button) {
    switch (button) {
        case SDL_CONTROLLER_BUTTON_A: return "A";
        case SDL_CONTROLLER_BUTTON_B: return "B";
        case SDL_CONTROLLER_BUTTON_X: return "X";
        case SDL_CONTROLLER_BUTTON_Y: return "Y";
        case SDL_CONTROLLER_BUTTON_BACK: return "Back";
        case SDL_CONTROLLER_BUTTON_GUIDE: return "Guide";
        case SDL_CONTROLLER_BUTTON_START: return "Start";
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "LStick";
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "RStick";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "LB";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB";
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return "DPadUp";
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "DPadDown";
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "DPadLeft";
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "DPadRight";
        default: break;
    }
    return "PadBtn";
}

const char* controllerAxisName(SDL_GameControllerAxis axis) {
    switch (axis) {
        case SDL_CONTROLLER_AXIS_LEFTX: return "LeftX";
        case SDL_CONTROLLER_AXIS_LEFTY: return "LeftY";
        case SDL_CONTROLLER_AXIS_RIGHTX: return "RightX";
        case SDL_CONTROLLER_AXIS_RIGHTY: return "RightY";
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: return "LTrigger";
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: return "RTrigger";
        default: break;
    }
    return "PadAxis";
}

InputBindingSpec makeKey(SDL_Scancode scancode) {
    InputBindingSpec binding;
    binding.deviceType = BindingDeviceType::KEY_SCANCODE;
    binding.code = static_cast<int>(scancode);
    return binding;
}

InputBindingSpec makeMouseButton(uint8_t button) {
    InputBindingSpec binding;
    binding.deviceType = BindingDeviceType::MOUSE_BUTTON;
    binding.code = static_cast<int>(button);
    return binding;
}

InputBindingSpec makeControllerButton(SDL_GameControllerButton button) {
    InputBindingSpec binding;
    binding.deviceType = BindingDeviceType::CONTROLLER_BUTTON;
    binding.code = static_cast<int>(button);
    return binding;
}

InputBindingSpec makeControllerAxis(SDL_GameControllerAxis axis, int direction) {
    InputBindingSpec binding;
    binding.deviceType = BindingDeviceType::CONTROLLER_AXIS;
    binding.code = static_cast<int>(axis);
    binding.direction = (direction >= 0) ? 1 : -1;
    return binding;
}

std::array<InputManager::BindingPair, InputManager::kBindableActionCount> buildDefaultBindings() {
    std::array<InputManager::BindingPair, InputManager::kBindableActionCount> out = {};
    out[static_cast<int>(BA::UI_ACCEPT)] = {makeKey(SDL_SCANCODE_RETURN), makeControllerButton(SDL_CONTROLLER_BUTTON_A)};
    out[static_cast<int>(BA::UI_CANCEL)] = {makeKey(SDL_SCANCODE_BACKSPACE), makeControllerButton(SDL_CONTROLLER_BUTTON_B)};
    out[static_cast<int>(BA::UI_LEFT)] = {makeKey(SDL_SCANCODE_LEFT), makeControllerButton(SDL_CONTROLLER_BUTTON_DPAD_LEFT)};
    out[static_cast<int>(BA::UI_RIGHT)] = {makeKey(SDL_SCANCODE_RIGHT), makeControllerButton(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)};
    out[static_cast<int>(BA::UI_UP)] = {makeKey(SDL_SCANCODE_UP), makeControllerButton(SDL_CONTROLLER_BUTTON_DPAD_UP)};
    out[static_cast<int>(BA::UI_DOWN)] = {makeKey(SDL_SCANCODE_DOWN), makeControllerButton(SDL_CONTROLLER_BUTTON_DPAD_DOWN)};
    out[static_cast<int>(BA::RESET)] = {makeKey(SDL_SCANCODE_R), makeControllerButton(SDL_CONTROLLER_BUTTON_Y)};
    out[static_cast<int>(BA::EXIT_GAME)] = {makeKey(SDL_SCANCODE_ESCAPE), makeControllerButton(SDL_CONTROLLER_BUTTON_BACK)};
    out[static_cast<int>(BA::FREE_LOOK_TOGGLE)] = {makeMouseButton(SDL_BUTTON_RIGHT), makeControllerAxis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1)};
    return out;
}

} // namespace

void InputManager::init() {
    SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
#ifdef __WIIU__
    KPADInit();
    WPADEnableURCC(1);
    for (int ch = 0; ch < 4; ++ch) {
        KPADEnableDPD(static_cast<KPADChan>(ch));
    }
#endif

    defaultBindings = buildDefaultBindings();
    bindings = defaultBindings;

    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (!SDL_IsGameController(i)) continue;
        if (!controller) {
            controller = SDL_GameControllerOpen(i);
        } else if (!tvSdlController) {
            tvSdlController = SDL_GameControllerOpen(i);
            break;
        }
    }
}

const char* InputManager::getBindableActionName(BindableActionId actionId) {
    const int index = static_cast<int>(actionId);
    if (index < 0 || index >= kBindableActionCount) {
        return "";
    }
    return kBindableActionNames[static_cast<std::size_t>(index)];
}

bool InputManager::tryParseBindableAction(const std::string& actionName, BindableActionId& out) {
    for (int i = 0; i < kBindableActionCount; ++i) {
        if (actionName == kBindableActionNames[static_cast<std::size_t>(i)]) {
            out = static_cast<BindableActionId>(i);
            return true;
        }
    }
    return false;
}

bool InputManager::tryParseRuntimeAction(const std::string& actionName, Action& out) {
    const std::string needle = stripSpaces(actionName);
    if (needle == "ui_accept") { out = ACTION_CONFIRM; return true; }
    if (needle == "ui_cancel" || needle == "debug_back") { out = ACTION_BACK; return true; }
    if (needle == "ui_left") { out = ACTION_CURSOR_LEFT; return true; }
    if (needle == "ui_right") { out = ACTION_CURSOR_RIGHT; return true; }
    if (needle == "ui_up") { out = ACTION_CURSOR_UP; return true; }
    if (needle == "ui_down") { out = ACTION_CURSOR_DOWN; return true; }
    if (needle == "reset") { out = ACTION_RESET; return true; }
    if (needle == "exitgame") { out = ACTION_EXIT_GAME; return true; }
    if (needle == "freelooktoggle") { out = ACTION_FREE_LOOK_TOGGLE; return true; }
    return false;
}

bool InputManager::isActionPressed(const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? state.isPressed(action) : false;
}

bool InputManager::isActionJustPressed(const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? state.isJustPressed(action) : false;
}

bool InputManager::isActionJustReleased(const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? state.isJustReleased(action) : false;
}

bool InputManager::isPlayerActionPressed(int playerIdx, const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? getPlayerState(playerIdx).isPressed(action) : false;
}

bool InputManager::isPlayerActionJustPressed(int playerIdx, const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? getPlayerState(playerIdx).isJustPressed(action) : false;
}

bool InputManager::isPlayerActionJustReleased(int playerIdx, const std::string& actionName) const {
    Action action = ACTION_CONFIRM;
    return tryParseRuntimeAction(actionName, action) ? getPlayerState(playerIdx).isJustReleased(action) : false;
}

bool InputManager::isKeyPressed(int keycode) const {
    const Uint8* kb = SDL_GetKeyboardState(nullptr);
    if (!kb || keycode < 0 || keycode >= SDL_NUM_SCANCODES) {
        return false;
    }
    return kb[keycode] != 0;
}

float InputManager::getActionStrength(const std::string& actionName) const {
    return isActionPressed(actionName) ? 1.0f : 0.0f;
}

void InputManager::handleEvent(const SDL_Event& event) {
    if (event.type==SDL_FINGERDOWN || event.type==SDL_FINGERMOTION || event.type==SDL_FINGERUP) {
        const Vec2 pos = {std::clamp(event.tfinger.x,0.f,1.f)*1280.f, std::clamp(event.tfinger.y,0.f,1.f)*720.f};
        if (event.type == SDL_FINGERDOWN) {
            state.touchActive = true;
            state.touchPos = pos;
            pendingTouchTap = true;
            pendingTouchTapPos = pos;
        } else if (event.type == SDL_FINGERMOTION) {
            state.touchActive = true;
            state.touchPos = pos;
            if (pendingTouchTap) pendingTouchTapPos = pos;
        } else {
            state.touchActive = false;
            if (!pendingTouchTap) state.touchPos = pos;
        }
    }
    if (!rebindActive) {
        return;
    }

    InputBindingSpec captured;
    BindingSlot slot = BindingSlot::KEYBOARD;
    bool valid = false;

    switch (event.type) {
        case SDL_KEYDOWN:
            if (event.key.repeat == 0) {
                captured = makeKey(event.key.keysym.scancode);
                slot = BindingSlot::KEYBOARD;
                valid = true;
            }
            break;
        case SDL_MOUSEBUTTONDOWN:
            captured = makeMouseButton(event.button.button);
            slot = BindingSlot::KEYBOARD;
            valid = true;
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            captured = makeControllerButton(static_cast<SDL_GameControllerButton>(event.cbutton.button));
            slot = BindingSlot::CONTROLLER;
            valid = true;
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (std::abs(event.caxis.value) >= 16000) {
                captured = makeControllerAxis(
                    static_cast<SDL_GameControllerAxis>(event.caxis.axis),
                    event.caxis.value >= 0 ? 1 : -1
                );
                slot = BindingSlot::CONTROLLER;
                valid = true;
            }
            break;
        case SDL_JOYBUTTONDOWN:
            captured.deviceType = BindingDeviceType::CONTROLLER_BUTTON;
            captured.code = event.jbutton.button;
            slot = BindingSlot::CONTROLLER;
            valid = true;
            break;
        case SDL_JOYAXISMOTION:
            if (std::abs(event.jaxis.value) >= 16000) {
                captured.deviceType = BindingDeviceType::CONTROLLER_AXIS;
                captured.code = event.jaxis.axis;
                captured.direction = (event.jaxis.value >= 0) ? 1 : -1;
                slot = BindingSlot::CONTROLLER;
                valid = true;
            }
            break;
        default:
            break;
    }

    if (!valid) {
        return;
    }

    assignBindingWithSwap(rebindAction, slot, captured);
    rebindActive = false;
    rebindCompleted = true;
    completedRebindAction = rebindAction;
}

bool InputManager::beginRebind(BindableActionId actionId) {
    rebindAction = actionId;
    rebindActive = true;
    rebindCompleted = false;
    return true;
}

void InputManager::cancelRebind() {
    rebindActive = false;
    rebindCompleted = false;
}

bool InputManager::consumeCompletedRebind(BindableActionId& actionId) {
    if (!rebindCompleted) {
        return false;
    }
    actionId = completedRebindAction;
    rebindCompleted = false;
    return true;
}

void InputManager::resetBindingsToDefault() {
    bindings = defaultBindings;
    rebindActive = false;
    rebindCompleted = false;
}

bool InputManager::bindingPressed(const InputBindingSpec& binding,
                                  const Uint8* kb,
                                  uint32_t mouseState,
                                  SDL_GameController* attachedController,
                                  float axisThreshold) const {
    switch (binding.deviceType) {
        case BindingDeviceType::KEY_SCANCODE:
            return kb && binding.code >= 0 && binding.code < SDL_NUM_SCANCODES
                && kb[binding.code] != 0;
        case BindingDeviceType::MOUSE_BUTTON:
            return (mouseState & SDL_BUTTON(static_cast<uint8_t>(binding.code))) != 0;
        case BindingDeviceType::CONTROLLER_BUTTON:
            return attachedController
                && SDL_GameControllerGetAttached(attachedController)
                && SDL_GameControllerGetButton(attachedController, static_cast<SDL_GameControllerButton>(binding.code)) != 0;
        case BindingDeviceType::CONTROLLER_AXIS:
            if (!attachedController || !SDL_GameControllerGetAttached(attachedController)) {
                return false;
            }
            {
                const int axisValue = SDL_GameControllerGetAxis(attachedController, static_cast<SDL_GameControllerAxis>(binding.code));
                if (binding.direction >= 0) {
                    return axisValue >= static_cast<int>(axisThreshold * 32767.0f);
                }
                return axisValue <= static_cast<int>(-axisThreshold * 32767.0f);
            }
        case BindingDeviceType::NONE:
        default:
            break;
    }
    return false;
}

void InputManager::applyBindableAction(BindableActionId actionId,
                                       Action runtimeAction,
                                       const Uint8* kb,
                                       uint32_t mouseState,
                                       SDL_GameController* attachedController,
                                       float axisThreshold) {
    const BindingPair& pair = bindings[static_cast<std::size_t>(static_cast<int>(actionId))];
    state.hold[runtimeAction] =
        bindingPressed(pair.keyboard, kb, mouseState, attachedController, axisThreshold) ||
        bindingPressed(pair.controller, kb, mouseState, attachedController, axisThreshold);
}

void InputManager::update(float dt) {
    if (controller && !SDL_GameControllerGetAttached(controller)) {
        SDL_GameControllerClose(controller);
        controller = nullptr;
    }
    if (tvSdlController && !SDL_GameControllerGetAttached(tvSdlController)) {
        SDL_GameControllerClose(tvSdlController);
        tvSdlController = nullptr;
    }
    if (!controller || !tvSdlController) {
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (!SDL_IsGameController(i)) continue;
            SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
            if (controller && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) == id) continue;
            if (tvSdlController && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(tvSdlController)) == id) continue;
            SDL_GameController* opened = SDL_GameControllerOpen(i);
            if (!opened) continue;
            if (!controller) controller = opened;
            else if (!tvSdlController) tvSdlController = opened;
            else SDL_GameControllerClose(opened);
        }
    }

    for (int i = 0; i < ACTION_COUNT; ++i) {
        lastState.hold[i] = state.hold[i];
        lastPlayerStates[0].hold[i] = playerStates[0].hold[i];
        lastPlayerStates[1].hold[i] = playerStates[1].hold[i];
    }

    const Vec2 previousCursor = state.cursorPos;
    const Vec2 prevP0Cursor = playerStates[0].cursorPos;
    const Vec2 prevP1Cursor = playerStates[1].cursorPos;
    state.cursorDelta = {0.0f, 0.0f};
    state.mouseMoved = false;

    int mx = 0;
    int my = 0;
    const uint32_t mouseState = SDL_GetMouseState(&mx, &my);
    const bool leftClick = (mouseState & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
    const bool rightClick = (mouseState & SDL_BUTTON(SDL_BUTTON_RIGHT)) != 0;
    const Uint8* kb = SDL_GetKeyboardState(nullptr);

    // ── Poll Wii U Pro Controller / Classic Controller / Wii Remote (+Nunchuk) (KPAD) ──
    bool kpadPresent = false;
    bool kpadHold[ACTION_COUNT] = {false};
    Vec2 kpadLeft{0.0f, 0.0f};
    Vec2 kpadRight{0.0f, 0.0f};
    bool kpadA = false;
    bool kpadB = false;
    bool kpadIrActive = false;
    Vec2 kpadIrPos = lastKpadIrPos;
    std::string detectedTvLabel = "None";

#ifdef __WIIU__
    for (int ch = 0; ch < 4; ++ch) {
        KPADStatus ks{};
        KPADError kerr = KPAD_ERROR_NO_SAMPLES;
        const int32_t count = KPADReadEx(static_cast<KPADChan>(ch), &ks, 1, &kerr);
        if (count <= 0 || kerr != KPAD_ERROR_OK) continue;
        if (ks.extensionType == WPAD_EXT_PRO_CONTROLLER) {
            kpadPresent = true;
            detectedTvLabel = "Wii U Pro Controller";
            const uint32_t h = ks.pro.hold;
            kpadA = (h & WPAD_PRO_BUTTON_A) != 0;
            kpadB = (h & WPAD_PRO_BUTTON_B) != 0;
            kpadHold[ACTION_CONFIRM] = kpadA;
            kpadHold[ACTION_BACK] = kpadB;
            kpadHold[ACTION_USE_ITEM] = (h & WPAD_PRO_BUTTON_X) != 0;
            kpadHold[ACTION_INSPECT] = (h & WPAD_PRO_BUTTON_Y) != 0;
            kpadHold[ACTION_RESET] = (h & WPAD_PRO_BUTTON_Y) != 0;
            kpadHold[ACTION_FREE_LOOK_TOGGLE] = (h & (WPAD_PRO_BUTTON_L | WPAD_PRO_BUTTON_ZL)) != 0;
            kpadHold[ACTION_SHOOT_SELF] = (h & (WPAD_PRO_BUTTON_L | WPAD_PRO_BUTTON_ZL)) != 0;
            kpadHold[ACTION_SHOOT_DEALER] = (h & (WPAD_PRO_BUTTON_R | WPAD_PRO_BUTTON_ZR)) != 0;
            kpadHold[ACTION_PAUSE] = (h & (WPAD_PRO_BUTTON_PLUS | WPAD_PRO_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_EXIT_GAME] = (h & (WPAD_PRO_BUTTON_PLUS | WPAD_PRO_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_CURSOR_UP] = (h & WPAD_PRO_BUTTON_UP) != 0;
            kpadHold[ACTION_CURSOR_DOWN] = (h & WPAD_PRO_BUTTON_DOWN) != 0;
            kpadHold[ACTION_CURSOR_LEFT] = (h & WPAD_PRO_BUTTON_LEFT) != 0;
            kpadHold[ACTION_CURSOR_RIGHT] = (h & WPAD_PRO_BUTTON_RIGHT) != 0;
            kpadLeft.x = applyDeadzone(ks.pro.leftStick.x, analogDeadzone);
            kpadLeft.y = applyDeadzone(-ks.pro.leftStick.y, analogDeadzone); // KPAD +Y is up; screen +Y is down
            kpadRight.x = applyDeadzone(ks.pro.rightStick.x, analogDeadzone);
            kpadRight.y = applyDeadzone(-ks.pro.rightStick.y, analogDeadzone);
            break;
        } else if (ks.extensionType == WPAD_EXT_CLASSIC || ks.extensionType == WPAD_EXT_MPLUS_CLASSIC) {
            kpadPresent = true;
            detectedTvLabel = "Wii Classic Controller";
            const uint32_t h = ks.classic.hold;
            kpadA = (h & WPAD_CLASSIC_BUTTON_A) != 0;
            kpadB = (h & WPAD_CLASSIC_BUTTON_B) != 0;
            kpadHold[ACTION_CONFIRM] = kpadA;
            kpadHold[ACTION_BACK] = kpadB;
            kpadHold[ACTION_USE_ITEM] = (h & WPAD_CLASSIC_BUTTON_X) != 0;
            kpadHold[ACTION_INSPECT] = (h & WPAD_CLASSIC_BUTTON_Y) != 0;
            kpadHold[ACTION_RESET] = (h & WPAD_CLASSIC_BUTTON_Y) != 0;
            kpadHold[ACTION_FREE_LOOK_TOGGLE] = (h & (WPAD_CLASSIC_BUTTON_L | WPAD_CLASSIC_BUTTON_ZL)) != 0;
            kpadHold[ACTION_SHOOT_SELF] = (h & (WPAD_CLASSIC_BUTTON_L | WPAD_CLASSIC_BUTTON_ZL)) != 0;
            kpadHold[ACTION_SHOOT_DEALER] = (h & (WPAD_CLASSIC_BUTTON_R | WPAD_CLASSIC_BUTTON_ZR)) != 0;
            kpadHold[ACTION_PAUSE] = (h & (WPAD_CLASSIC_BUTTON_PLUS | WPAD_CLASSIC_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_EXIT_GAME] = (h & (WPAD_CLASSIC_BUTTON_PLUS | WPAD_CLASSIC_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_CURSOR_UP] = (h & WPAD_CLASSIC_BUTTON_UP) != 0;
            kpadHold[ACTION_CURSOR_DOWN] = (h & WPAD_CLASSIC_BUTTON_DOWN) != 0;
            kpadHold[ACTION_CURSOR_LEFT] = (h & WPAD_CLASSIC_BUTTON_LEFT) != 0;
            kpadHold[ACTION_CURSOR_RIGHT] = (h & WPAD_CLASSIC_BUTTON_RIGHT) != 0;
            kpadLeft.x = applyDeadzone(ks.classic.leftStick.x, analogDeadzone);
            kpadLeft.y = applyDeadzone(-ks.classic.leftStick.y, analogDeadzone);
            kpadRight.x = applyDeadzone(ks.classic.rightStick.x, analogDeadzone);
            kpadRight.y = applyDeadzone(-ks.classic.rightStick.y, analogDeadzone);
            break;
        } else if (ks.extensionType == WPAD_EXT_NUNCHUK || ks.extensionType == WPAD_EXT_MPLUS_NUNCHUK) {
            kpadPresent = true;
            detectedTvLabel = "Wii Remote + Nunchuk";
            const uint32_t h = ks.hold;
            const uint32_t nh = ks.nunchuk.hold;
            kpadA = (h & WPAD_BUTTON_A) != 0;
            kpadB = (h & WPAD_BUTTON_B) != 0;
            kpadHold[ACTION_CONFIRM] = kpadA;
            kpadHold[ACTION_BACK] = kpadB;
            kpadHold[ACTION_USE_ITEM] = (nh & WPAD_NUNCHUK_BUTTON_C) != 0;
            kpadHold[ACTION_INSPECT] = (h & WPAD_BUTTON_1) != 0;
            kpadHold[ACTION_RESET] = (h & WPAD_BUTTON_1) != 0;
            kpadHold[ACTION_FREE_LOOK_TOGGLE] = (nh & WPAD_NUNCHUK_BUTTON_Z) != 0;
            kpadHold[ACTION_SHOOT_SELF] = (nh & WPAD_NUNCHUK_BUTTON_Z) != 0;
            kpadHold[ACTION_SHOOT_DEALER] = (h & WPAD_BUTTON_2) != 0;
            kpadHold[ACTION_PAUSE] = (h & (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_EXIT_GAME] = (h & (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_CURSOR_UP] = (h & WPAD_BUTTON_UP) != 0;
            kpadHold[ACTION_CURSOR_DOWN] = (h & WPAD_BUTTON_DOWN) != 0;
            kpadHold[ACTION_CURSOR_LEFT] = (h & WPAD_BUTTON_LEFT) != 0;
            kpadHold[ACTION_CURSOR_RIGHT] = (h & WPAD_BUTTON_RIGHT) != 0;
            kpadLeft.x = applyDeadzone(ks.nunchuk.stick.x, analogDeadzone);
            kpadLeft.y = applyDeadzone(-ks.nunchuk.stick.y, analogDeadzone);
            if (ks.posValid > 0 && std::isfinite(ks.pos.x) && std::isfinite(ks.pos.y)) {
                kpadIrActive = true;
                kpadIrPos.x = std::clamp((ks.pos.x + 1.0f) * 0.5f, 0.0f, 1.0f) * 1280.0f;
                kpadIrPos.y = std::clamp((ks.pos.y + 1.0f) * 0.5f, 0.0f, 1.0f) * 720.0f;
            }
            break;
        } else if (ks.extensionType == WPAD_EXT_CORE || ks.extensionType == WPAD_EXT_MPLUS) {
            kpadPresent = true;
            detectedTvLabel = (ks.extensionType == WPAD_EXT_MPLUS) ? "Wii Remote Plus" : "Wii Remote";
            const uint32_t h = ks.hold;
            kpadA = (h & WPAD_BUTTON_A) != 0;
            kpadB = (h & WPAD_BUTTON_B) != 0;
            kpadHold[ACTION_CONFIRM] = kpadA;
            kpadHold[ACTION_BACK] = kpadB;
            kpadHold[ACTION_USE_ITEM] = (h & WPAD_BUTTON_1) != 0;
            kpadHold[ACTION_INSPECT] = (h & WPAD_BUTTON_2) != 0;
            kpadHold[ACTION_RESET] = (h & WPAD_BUTTON_2) != 0;
            kpadHold[ACTION_FREE_LOOK_TOGGLE] = (h & WPAD_BUTTON_1) != 0;
            kpadHold[ACTION_SHOOT_SELF] = (h & WPAD_BUTTON_1) != 0;
            kpadHold[ACTION_SHOOT_DEALER] = (h & WPAD_BUTTON_2) != 0;
            kpadHold[ACTION_PAUSE] = (h & (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_EXIT_GAME] = (h & (WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS)) != 0;
            kpadHold[ACTION_CURSOR_UP] = (h & WPAD_BUTTON_UP) != 0;
            kpadHold[ACTION_CURSOR_DOWN] = (h & WPAD_BUTTON_DOWN) != 0;
            kpadHold[ACTION_CURSOR_LEFT] = (h & WPAD_BUTTON_LEFT) != 0;
            kpadHold[ACTION_CURSOR_RIGHT] = (h & WPAD_BUTTON_RIGHT) != 0;
            if (ks.posValid > 0 && std::isfinite(ks.pos.x) && std::isfinite(ks.pos.y)) {
                kpadIrActive = true;
                kpadIrPos.x = std::clamp((ks.pos.x + 1.0f) * 0.5f, 0.0f, 1.0f) * 1280.0f;
                kpadIrPos.y = std::clamp((ks.pos.y + 1.0f) * 0.5f, 0.0f, 1.0f) * 720.0f;
            }
            break;
        }
    }
#endif

    // Secondary SDL controller fallback for Cemu / desktop testing (e.g. Controller 2 = TV Pro Controller)
    bool tvSdlPresent = (tvSdlController && SDL_GameControllerGetAttached(tvSdlController));
    if (!kpadPresent && tvSdlPresent) {
        detectedTvLabel = "Controller 2 (TV)";
        kpadA = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_A) != 0;
        kpadB = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_B) != 0;
        kpadHold[ACTION_CONFIRM] = kpadA;
        kpadHold[ACTION_BACK] = kpadB;
        kpadHold[ACTION_USE_ITEM] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_X) != 0;
        kpadHold[ACTION_INSPECT] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_Y) != 0;
        kpadHold[ACTION_RESET] = kpadHold[ACTION_INSPECT];
        const bool lSh = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
        const bool rSh = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
        const bool lTr = SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 12000;
        const bool rTr = SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 12000;
        kpadHold[ACTION_FREE_LOOK_TOGGLE] = lSh || lTr;
        kpadHold[ACTION_SHOOT_SELF] = lSh || lTr;
        kpadHold[ACTION_SHOOT_DEALER] = rSh || rTr;
        kpadHold[ACTION_PAUSE] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_START) != 0
                              || SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_BACK) != 0;
        kpadHold[ACTION_EXIT_GAME] = kpadHold[ACTION_PAUSE];
        kpadHold[ACTION_CURSOR_UP] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
        kpadHold[ACTION_CURSOR_DOWN] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
        kpadHold[ACTION_CURSOR_LEFT] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
        kpadHold[ACTION_CURSOR_RIGHT] = SDL_GameControllerGetButton(tvSdlController, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
        kpadLeft.x = applyDeadzone(static_cast<float>(SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_LEFTX)) / 32767.0f, analogDeadzone);
        kpadLeft.y = applyDeadzone(static_cast<float>(SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_LEFTY)) / 32767.0f, analogDeadzone);
        kpadRight.x = applyDeadzone(static_cast<float>(SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_RIGHTX)) / 32767.0f, analogDeadzone);
        kpadRight.y = applyDeadzone(static_cast<float>(SDL_GameControllerGetAxis(tvSdlController, SDL_CONTROLLER_AXIS_RIGHTY)) / 32767.0f, analogDeadzone);
    }

    tvControllerConnected = kpadPresent || tvSdlPresent;
    tvControllerLabel = detectedTvLabel;

    // ── Primary Controller (Wii U GamePad / VPAD via SDL index 0) ──
    applyBindableAction(BA::UI_ACCEPT, ACTION_CONFIRM, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::UI_CANCEL, ACTION_BACK, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::UI_LEFT, ACTION_CURSOR_LEFT, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::UI_RIGHT, ACTION_CURSOR_RIGHT, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::UI_UP, ACTION_CURSOR_UP, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::UI_DOWN, ACTION_CURSOR_DOWN, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::RESET, ACTION_RESET, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::EXIT_GAME, ACTION_EXIT_GAME, kb, mouseState, controller, 0.5f);
    applyBindableAction(BA::FREE_LOOK_TOGGLE, ACTION_FREE_LOOK_TOGGLE, kb, mouseState, controller, 0.5f);

    bool padUseItem = false;
    bool padInspect = false;
    bool padShootSelf = false;
    bool padShootDealer = false;
    bool padPause = false;
    float stickX = 0.0f;
    float stickY = 0.0f;
    float rStickX = 0.0f;
    float rStickY = 0.0f;

    if (controller && SDL_GameControllerGetAttached(controller)) {
        padUseItem = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_X) != 0;
        padInspect = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_Y) != 0;
        padPause = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_START) != 0;

        const bool lShoulder = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
        const bool rShoulder = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
        const bool lTrigger = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 12000;
        const bool rTrigger = SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 12000;
        padShootSelf = lShoulder || lTrigger;
        padShootDealer = rShoulder || rTrigger;

        stickX = static_cast<float>(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTX)) / 32767.0f;
        stickY = static_cast<float>(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTY)) / 32767.0f;
        stickX = applyDeadzone(stickX, analogDeadzone);
        stickY = applyDeadzone(stickY, analogDeadzone);

        rStickX = static_cast<float>(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTX)) / 32767.0f;
        rStickY = static_cast<float>(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTY)) / 32767.0f;
        rStickX = applyDeadzone(rStickX, analogDeadzone);
        rStickY = applyDeadzone(rStickY, analogDeadzone);
    }

    const bool padA = controller && SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_A);
    const bool padB = controller && SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_B);

    // Stabilize Wii Remote IR and resistive GamePad touch against ±1..3 px
    // sensor noise so hovering on an item's edge never jitters across its border.
    if (kpadIrActive) {
        if (!hasFilteredKpadIr) {
            filteredKpadIrPos = kpadIrPos;
            hasFilteredKpadIr = true;
        } else {
            const float dx = kpadIrPos.x - filteredKpadIrPos.x;
            const float dy = kpadIrPos.y - filteredKpadIrPos.y;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist >= 20.0f) {
                filteredKpadIrPos = kpadIrPos;
            } else if (dist >= 3.0f) {
                const float alpha = 0.35f + 0.65f * ((dist - 3.0f) / 17.0f);
                filteredKpadIrPos.x += dx * alpha;
                filteredKpadIrPos.y += dy * alpha;
            }
        }
        kpadIrPos = filteredKpadIrPos;
    } else {
        hasFilteredKpadIr = false;
    }
    const bool touchDownThisFrame = state.touchActive || pendingTouchTap;
    if (!state.touchActive && pendingTouchTap) {
        state.touchPos = pendingTouchTapPos;
    }
    if (touchDownThisFrame) {
        if (!lastTouchActive || pendingTouchTap) {
            filteredTouchPos = state.touchPos;
        } else {
            const float dx = state.touchPos.x - filteredTouchPos.x;
            const float dy = state.touchPos.y - filteredTouchPos.y;
            if (dx * dx + dy * dy >= 2.5f * 2.5f) {
                filteredTouchPos = state.touchPos;
            }
        }
        state.touchPos = filteredTouchPos;
    }
    lastTouchActive = touchDownThisFrame;
    pendingTouchTap = false;

    // ── Player 1 (DRC / Wii U GamePad + Touchscreen) ──
    for (int i = 0; i < ACTION_COUNT; ++i) playerStates[1].hold[i] = state.hold[i];
    playerStates[1].hold[ACTION_USE_ITEM] = padUseItem;
    playerStates[1].hold[ACTION_INSPECT] = padInspect;
    playerStates[1].hold[ACTION_SHOOT_SELF] = padShootSelf;
    playerStates[1].hold[ACTION_SHOOT_DEALER] = padShootDealer;
    playerStates[1].hold[ACTION_FREE_LOOK_TOGGLE] = playerStates[1].hold[ACTION_FREE_LOOK_TOGGLE] || padShootSelf;
    playerStates[1].hold[ACTION_PAUSE] = playerStates[1].hold[ACTION_EXIT_GAME] || padPause;
    playerStates[1].hold[ACTION_EXIT_GAME] = playerStates[1].hold[ACTION_EXIT_GAME] || padPause;
    playerStates[1].leftStick = {stickX, stickY};
    playerStates[1].rightStick = {rStickX, rStickY};
    playerStates[1].touchActive = touchDownThisFrame;
    playerStates[1].touchPos = state.touchPos;
    playerStates[1].usingController = false;
    playerStates[1].pointerPrimaryDown = touchDownThisFrame || padA;
    playerStates[1].pointerPrimaryTriggered = playerStates[1].pointerPrimaryDown && !lastPlayerPrimaryDown[1];
    lastPlayerPrimaryDown[1] = playerStates[1].pointerPrimaryDown;
    playerStates[1].pointerSecondaryDown = playerStates[1].hold[ACTION_FREE_LOOK_TOGGLE];
    playerStates[1].pointerSecondaryTriggered = playerStates[1].pointerSecondaryDown && !lastPlayerSecondaryDown[1];
    lastPlayerSecondaryDown[1] = playerStates[1].pointerSecondaryDown;
    {
        float sx = stickX, sy = stickY;
        if (playerStates[1].hold[ACTION_CURSOR_UP] && sy >= 0.0f) sy -= 1.0f;
        if (playerStates[1].hold[ACTION_CURSOR_DOWN] && sy <= 0.0f) sy += 1.0f;
        if (playerStates[1].hold[ACTION_CURSOR_LEFT] && sx >= 0.0f) sx -= 1.0f;
        if (playerStates[1].hold[ACTION_CURSOR_RIGHT] && sx <= 0.0f) sx += 1.0f;
        playerStates[1].cursorPos.x = std::clamp(playerStates[1].cursorPos.x + sx * cursorSpeed * dt, 0.0f, 1280.0f);
        playerStates[1].cursorPos.y = std::clamp(playerStates[1].cursorPos.y + sy * cursorSpeed * dt, 0.0f, 720.0f);
        if (touchDownThisFrame) playerStates[1].cursorPos = state.touchPos;
        playerStates[1].cursorDelta = {playerStates[1].cursorPos.x - prevP1Cursor.x, playerStates[1].cursorPos.y - prevP1Cursor.y};
        playerStates[1].mouseMoved = (playerStates[1].cursorDelta.x != 0.0f || playerStates[1].cursorDelta.y != 0.0f);
    }

    // ── Player 0 (TV / Wii U Pro Controller / Classic / Nunchuk / SDL Pad 2 / Host Mouse+KB) ──
    for (int i = 0; i < ACTION_COUNT; ++i) {
        playerStates[0].hold[i] = kpadHold[i];
    }
    // On Cemu / host desktop when no secondary pad is attached, allow KB/Mouse to control TV player too
    if (!tvControllerConnected) {
        playerStates[0].hold[ACTION_CONFIRM] = leftClick || kb[SDL_SCANCODE_SPACE] || kb[SDL_SCANCODE_RETURN];
        playerStates[0].hold[ACTION_BACK] = kb[SDL_SCANCODE_BACKSPACE] || rightClick;
        playerStates[0].hold[ACTION_CURSOR_UP] = kb[SDL_SCANCODE_W] || kb[SDL_SCANCODE_UP];
        playerStates[0].hold[ACTION_CURSOR_DOWN] = kb[SDL_SCANCODE_S] || kb[SDL_SCANCODE_DOWN];
        playerStates[0].hold[ACTION_CURSOR_LEFT] = kb[SDL_SCANCODE_A] || kb[SDL_SCANCODE_LEFT];
        playerStates[0].hold[ACTION_CURSOR_RIGHT] = kb[SDL_SCANCODE_D] || kb[SDL_SCANCODE_RIGHT];
        playerStates[0].hold[ACTION_FREE_LOOK_TOGGLE] = rightClick;
        playerStates[0].hold[ACTION_PAUSE] = kb[SDL_SCANCODE_ESCAPE];
        playerStates[0].hold[ACTION_EXIT_GAME] = kb[SDL_SCANCODE_ESCAPE];
    }
    playerStates[0].leftStick = kpadLeft;
    playerStates[0].rightStick = kpadRight;
    playerStates[0].touchActive = false;
    playerStates[0].usingController = false;
    playerStates[0].pointerPrimaryDown = kpadA || (!tvControllerConnected && leftClick);
    playerStates[0].pointerPrimaryTriggered = playerStates[0].pointerPrimaryDown && !lastPlayerPrimaryDown[0];
    lastPlayerPrimaryDown[0] = playerStates[0].pointerPrimaryDown;
    playerStates[0].pointerSecondaryDown = playerStates[0].hold[ACTION_FREE_LOOK_TOGGLE];
    playerStates[0].pointerSecondaryTriggered = playerStates[0].pointerSecondaryDown && !lastPlayerSecondaryDown[0];
    lastPlayerSecondaryDown[0] = playerStates[0].pointerSecondaryDown;
    {
        if (kpadIrActive) {
            playerStates[0].cursorPos = kpadIrPos;
        } else {
            float sx = kpadLeft.x, sy = kpadLeft.y;
            if (playerStates[0].hold[ACTION_CURSOR_UP] && sy >= 0.0f) sy -= 1.0f;
            if (playerStates[0].hold[ACTION_CURSOR_DOWN] && sy <= 0.0f) sy += 1.0f;
            if (playerStates[0].hold[ACTION_CURSOR_LEFT] && sx >= 0.0f) sx -= 1.0f;
            if (playerStates[0].hold[ACTION_CURSOR_RIGHT] && sx <= 0.0f) sx += 1.0f;
            playerStates[0].cursorPos.x = std::clamp(playerStates[0].cursorPos.x + sx * cursorSpeed * dt, 0.0f, 1280.0f);
            playerStates[0].cursorPos.y = std::clamp(playerStates[0].cursorPos.y + sy * cursorSpeed * dt, 0.0f, 720.0f);
        }
    }

    // ── Combined State (Single-Player & Menus: accept GamePad OR Pro/Classic Controller OR KB/Mouse) ──
    state.hold[ACTION_CONFIRM] = state.hold[ACTION_CONFIRM] || leftClick || kb[SDL_SCANCODE_SPACE] || kpadHold[ACTION_CONFIRM];
    state.hold[ACTION_BACK] = state.hold[ACTION_BACK] || kpadHold[ACTION_BACK];
    state.hold[ACTION_CURSOR_UP] = state.hold[ACTION_CURSOR_UP] || kpadHold[ACTION_CURSOR_UP];
    state.hold[ACTION_CURSOR_DOWN] = state.hold[ACTION_CURSOR_DOWN] || kpadHold[ACTION_CURSOR_DOWN];
    state.hold[ACTION_CURSOR_LEFT] = state.hold[ACTION_CURSOR_LEFT] || kpadHold[ACTION_CURSOR_LEFT];
    state.hold[ACTION_CURSOR_RIGHT] = state.hold[ACTION_CURSOR_RIGHT] || kpadHold[ACTION_CURSOR_RIGHT];
    state.hold[ACTION_USE_ITEM] = kb[SDL_SCANCODE_E] || kb[SDL_SCANCODE_X] || padUseItem || kpadHold[ACTION_USE_ITEM];
    state.hold[ACTION_INSPECT] = kb[SDL_SCANCODE_F] || padInspect || kpadHold[ACTION_INSPECT];
    state.hold[ACTION_SHOOT_SELF] = kb[SDL_SCANCODE_Q] || padShootSelf || kpadHold[ACTION_SHOOT_SELF];
    state.hold[ACTION_SHOOT_DEALER] = kb[SDL_SCANCODE_R] || rightClick || padShootDealer || kpadHold[ACTION_SHOOT_DEALER];
    state.hold[ACTION_PAUSE] = state.hold[ACTION_EXIT_GAME] || padPause || kpadHold[ACTION_PAUSE];
    state.hold[ACTION_EXIT_GAME] = state.hold[ACTION_EXIT_GAME] || padPause || kpadHold[ACTION_EXIT_GAME];
    state.hold[ACTION_FREE_LOOK_TOGGLE] = state.hold[ACTION_FREE_LOOK_TOGGLE] || kpadHold[ACTION_FREE_LOOK_TOGGLE];

    if (std::fabs(kpadLeft.x) > std::fabs(stickX)) stickX = kpadLeft.x;
    if (std::fabs(kpadLeft.y) > std::fabs(stickY)) stickY = kpadLeft.y;
    if (std::fabs(kpadRight.x) > std::fabs(rStickX)) rStickX = kpadRight.x;
    if (std::fabs(kpadRight.y) > std::fabs(rStickY)) rStickY = kpadRight.y;
    state.leftStick = {stickX, stickY};
    state.rightStick = {rStickX, rStickY};

    if (state.hold[ACTION_CURSOR_UP] && stickY >= 0.0f) stickY -= 1.0f;
    if (state.hold[ACTION_CURSOR_DOWN] && stickY <= 0.0f) stickY += 1.0f;
    if (state.hold[ACTION_CURSOR_LEFT] && stickX >= 0.0f) stickX -= 1.0f;
    if (state.hold[ACTION_CURSOR_RIGHT] && stickX <= 0.0f) stickX += 1.0f;

    for (int i = 0; i < ACTION_COUNT; ++i) {
        state.trigger[i] = state.hold[i] && !lastState.hold[i];
        state.release[i] = !state.hold[i] && lastState.hold[i];
        playerStates[0].trigger[i] = playerStates[0].hold[i] && !lastPlayerStates[0].hold[i];
        playerStates[0].release[i] = !playerStates[0].hold[i] && lastPlayerStates[0].hold[i];
        playerStates[1].trigger[i] = playerStates[1].hold[i] && !lastPlayerStates[1].hold[i];
        playerStates[1].release[i] = !playerStates[1].hold[i] && lastPlayerStates[1].hold[i];
    }

    // Touch is an absolute pointer in every scene, including the menu. Only
    // GamePad/Pro A's pointer emulation depends on gameplay pointer-control mode.
    state.pointerPrimaryDown = leftClick || touchDownThisFrame || (pointerControls && (padA || kpadA));
    state.pointerPrimaryTriggered = state.pointerPrimaryDown && !lastPointerPrimaryDown;
    lastPointerPrimaryDown = state.pointerPrimaryDown;

    state.cursorPos.x += stickX * cursorSpeed * dt;
    state.cursorPos.y += stickY * cursorSpeed * dt;
    state.cursorPos.x = std::clamp(state.cursorPos.x, 0.0f, 1280.0f);
    state.cursorPos.y = std::clamp(state.cursorPos.y, 0.0f, 720.0f);

    int mXrel = 0;
    int mYrel = 0;
    SDL_GetRelativeMouseState(&mXrel, &mYrel);
    if (mXrel != 0 || mYrel != 0) {
        state.cursorDelta = {static_cast<float>(mXrel), static_cast<float>(mYrel)};
        state.mouseMoved = true;
        state.cursorPos.x = std::clamp(state.cursorPos.x + static_cast<float>(mXrel), 0.0f, 1280.0f);
        state.cursorPos.y = std::clamp(state.cursorPos.y + static_cast<float>(mYrel), 0.0f, 720.0f);
        if (!tvControllerConnected) {
            playerStates[0].cursorPos.x = std::clamp(playerStates[0].cursorPos.x + static_cast<float>(mXrel), 0.0f, 1280.0f);
            playerStates[0].cursorPos.y = std::clamp(playerStates[0].cursorPos.y + static_cast<float>(mYrel), 0.0f, 720.0f);
        }
    }
    const bool nonIrCursorMoved = touchDownThisFrame || mXrel != 0 || mYrel != 0
        || std::fabs(stickX) > 0.001f || std::fabs(stickY) > 0.001f;
    if (nonIrCursorMoved) {
        irOwnsSharedCursor = false;
    }
    if (touchDownThisFrame) {
        state.cursorPos = state.touchPos;
    } else if (kpadIrActive) {
        const float irDx = kpadIrPos.x - lastKpadIrPos.x;
        const float irDy = kpadIrPos.y - lastKpadIrPos.y;
        const float irMoveSq = irDx * irDx + irDy * irDy;
        if (irOwnsSharedCursor || !lastKpadIrActive || irMoveSq > 36.0f || kpadA || kpadB) {
            irOwnsSharedCursor = true;
            state.cursorPos = kpadIrPos;
            lastKpadIrPos = kpadIrPos;
        }
    } else {
        irOwnsSharedCursor = false;
    }
    lastKpadIrActive = kpadIrActive;
    state.cursorDelta = {state.cursorPos.x - previousCursor.x, state.cursorPos.y - previousCursor.y};
    state.mouseMoved = state.cursorDelta.x != 0 || state.cursorDelta.y != 0;
    playerStates[0].cursorDelta = {playerStates[0].cursorPos.x - prevP0Cursor.x, playerStates[0].cursorPos.y - prevP0Cursor.y};
    playerStates[0].mouseMoved = (playerStates[0].cursorDelta.x != 0.0f || playerStates[0].cursorDelta.y != 0.0f);
}

void InputManager::assignBindingWithSwap(BindableActionId actionId, BindingSlot slot, const InputBindingSpec& newBinding) {
    const std::size_t index = static_cast<std::size_t>(static_cast<int>(actionId));
    InputBindingSpec* target = (slot == BindingSlot::KEYBOARD)
        ? &bindings[index].keyboard
        : &bindings[index].controller;
    const InputBindingSpec oldBinding = *target;

    for (int i = 0; i < kBindableActionCount; ++i) {
        if (i == static_cast<int>(actionId)) {
            continue;
        }
        InputBindingSpec& other = (slot == BindingSlot::KEYBOARD)
            ? bindings[static_cast<std::size_t>(i)].keyboard
            : bindings[static_cast<std::size_t>(i)].controller;
        if (other == newBinding) {
            other = oldBinding;
        }
    }

    *target = newBinding;
}

std::string InputManager::formatBindingDisplay(const InputBindingSpec& binding) {
    switch (binding.deviceType) {
        case BindingDeviceType::KEY_SCANCODE: {
            const char* name = SDL_GetScancodeName(static_cast<SDL_Scancode>(binding.code));
            if (!name || name[0] == '\0') {
                return "Key";
            }
            return stripSpaces(name);
        }
        case BindingDeviceType::MOUSE_BUTTON:
            switch (binding.code) {
                case SDL_BUTTON_LEFT: return "MouseLeft";
                case SDL_BUTTON_MIDDLE: return "MouseMiddle";
                case SDL_BUTTON_RIGHT: return "MouseRight";
                default: break;
            }
            return "Mouse";
        case BindingDeviceType::CONTROLLER_BUTTON:
            return controllerButtonName(static_cast<SDL_GameControllerButton>(binding.code));
        case BindingDeviceType::CONTROLLER_AXIS:
            return std::string(controllerAxisName(static_cast<SDL_GameControllerAxis>(binding.code)))
                + (binding.direction >= 0 ? "+" : "-");
        case BindingDeviceType::NONE:
        default:
            break;
    }
    return "-";
}

std::string InputManager::getBindingDisplayText(BindableActionId actionId) const {
    const BindingPair& pair = bindings[static_cast<std::size_t>(static_cast<int>(actionId))];
    return formatBindingDisplay(pair.keyboard) + ", " + formatBindingDisplay(pair.controller);
}

std::string InputManager::getBindingDisplayText(const std::string& actionName) const {
    BindableActionId actionId = BindableActionId::UI_ACCEPT;
    if (!tryParseBindableAction(actionName, actionId)) {
        return {};
    }
    return getBindingDisplayText(actionId);
}

std::string InputManager::serializeBinding(const InputBindingSpec& binding) {
    switch (binding.deviceType) {
        case BindingDeviceType::KEY_SCANCODE:
            return "keyscan:" + std::to_string(binding.code);
        case BindingDeviceType::MOUSE_BUTTON:
            return "mouse:" + std::to_string(binding.code);
        case BindingDeviceType::CONTROLLER_BUTTON:
            return "padbtn:" + std::to_string(binding.code);
        case BindingDeviceType::CONTROLLER_AXIS:
            return "padaxis:" + std::to_string(binding.code) + ":" + std::to_string(binding.direction);
        case BindingDeviceType::NONE:
        default:
            break;
    }
    return "none";
}

bool InputManager::deserializeBinding(const std::string& token, InputBindingSpec& out) {
    if (token == "none" || token.empty()) {
        out = InputBindingSpec();
        return true;
    }

    std::stringstream ss(token);
    std::string kind;
    if (!std::getline(ss, kind, ':')) {
        return false;
    }

    std::string first;
    if (!std::getline(ss, first, ':')) {
        return false;
    }

    if (kind == "keyscan") {
        out.deviceType = BindingDeviceType::KEY_SCANCODE;
        out.code = std::stoi(first);
        out.direction = 0;
        return true;
    }
    if (kind == "mouse") {
        out.deviceType = BindingDeviceType::MOUSE_BUTTON;
        out.code = std::stoi(first);
        out.direction = 0;
        return true;
    }
    if (kind == "padbtn") {
        out.deviceType = BindingDeviceType::CONTROLLER_BUTTON;
        out.code = std::stoi(first);
        out.direction = 0;
        return true;
    }
    if (kind == "padaxis") {
        std::string second;
        if (!std::getline(ss, second, ':')) {
            return false;
        }
        out.deviceType = BindingDeviceType::CONTROLLER_AXIS;
        out.code = std::stoi(first);
        out.direction = std::stoi(second);
        if (out.direction == 0) {
            out.direction = 1;
        }
        return true;
    }
    return false;
}

std::string InputManager::serializeBindingToken(BindableActionId actionId, BindingSlot slot) const {
    const BindingPair& pair = bindings[static_cast<std::size_t>(static_cast<int>(actionId))];
    return serializeBinding(slot == BindingSlot::KEYBOARD ? pair.keyboard : pair.controller);
}

bool InputManager::deserializeBindingToken(const std::string& actionName, BindingSlot slot, const std::string& token) {
    BindableActionId actionId = BindableActionId::UI_ACCEPT;
    if (!tryParseBindableAction(actionName, actionId)) {
        return false;
    }
    InputBindingSpec parsed;
    if (!deserializeBinding(token, parsed)) {
        return false;
    }
    BindingPair& pair = bindings[static_cast<std::size_t>(static_cast<int>(actionId))];
    if (slot == BindingSlot::KEYBOARD) {
        pair.keyboard = parsed;
    } else {
        pair.controller = parsed;
    }
    return true;
}
