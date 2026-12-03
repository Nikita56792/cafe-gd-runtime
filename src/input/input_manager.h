#pragma once

#include <array>
#include <cstdint>
#include <string>

#include <SDL2/SDL.h>

#include "../math/math.h"

enum Action {
    ACTION_CONFIRM,
    ACTION_BACK,
    ACTION_USE_ITEM,
    ACTION_INSPECT,
    ACTION_SHOOT_SELF,
    ACTION_SHOOT_DEALER,
    ACTION_PAUSE,
    ACTION_CURSOR_UP,
    ACTION_CURSOR_DOWN,
    ACTION_CURSOR_LEFT,
    ACTION_CURSOR_RIGHT,
    ACTION_RESET,
    ACTION_EXIT_GAME,
    ACTION_FREE_LOOK_TOGGLE,
    ACTION_COUNT
};

enum class BindingSlot {
    KEYBOARD = 0,
    CONTROLLER = 1,
};

enum class BindingDeviceType {
    NONE = 0,
    KEY_SCANCODE,
    MOUSE_BUTTON,
    CONTROLLER_BUTTON,
    CONTROLLER_AXIS,
};

enum class BindableActionId {
    UI_ACCEPT = 0,
    UI_CANCEL,
    UI_LEFT,
    UI_RIGHT,
    UI_UP,
    UI_DOWN,
    RESET,
    EXIT_GAME,
    FREE_LOOK_TOGGLE,
    COUNT
};

struct InputBindingSpec {
    BindingDeviceType deviceType = BindingDeviceType::NONE;
    int code = 0;
    int direction = 0;

    bool operator==(const InputBindingSpec& other) const {
        return deviceType == other.deviceType && code == other.code && direction == other.direction;
    }

    bool operator!=(const InputBindingSpec& other) const {
        return !(*this == other);
    }
};

struct InputState {
    bool hold[ACTION_COUNT] = {false};
    bool trigger[ACTION_COUNT] = {false};
    bool release[ACTION_COUNT] = {false};

    Vec2 cursorPos = {640.0f, 360.0f};
    Vec2 cursorDelta = {0.0f, 0.0f};
    bool mouseMoved = false;
    bool pointerPrimaryDown = false;
    bool pointerPrimaryTriggered = false;

    bool touchActive = false;
    Vec2 touchPos = {0.0f, 0.0f};
    Vec2 leftStick = {0.0f, 0.0f};
    Vec2 rightStick = {0.0f, 0.0f};
    bool pointerSecondaryDown = false;
    bool pointerSecondaryTriggered = false;
    bool usingController = true;

    bool isPressed(Action a) const { return hold[a]; }
    bool isJustPressed(Action a) const { return trigger[a]; }
    bool isJustReleased(Action a) const { return release[a]; }
};

class InputManager {
public:
    static constexpr int kBindableActionCount = static_cast<int>(BindableActionId::COUNT);

    struct BindingPair {
        InputBindingSpec keyboard;
        InputBindingSpec controller;
    };

    void init();
    void handleEvent(const SDL_Event& event);
    void update(float dt);
    void setPointerControls(bool enabled) { pointerControls=enabled; }
    bool isPointerControlsEnabled() const { return pointerControls; }
    void setDualPlayerMode(bool enabled) { dualPlayerMode = enabled; }
    bool isDualPlayerMode() const { return dualPlayerMode; }

    const InputState& getState() const { return state; }
    // Dual-screen local multiplayer per-player input:
    //   playerIdx == 0: TV player (Wii U Pro / Classic / Nunchuk / SDL secondary pad)
    //   playerIdx == 1: GamePad (DRC) player (VPAD / SDL primary pad + touchscreen)
    const InputState& getPlayerState(int playerIdx) const {
        return playerStates[playerIdx == 1 ? 1 : 0];
    }
    bool hasTvController() const { return tvControllerConnected; }
    std::string tvControllerName() const { return tvControllerLabel; }
    bool isActionPressed(const std::string& actionName) const;
    bool isActionJustPressed(const std::string& actionName) const;
    bool isActionJustReleased(const std::string& actionName) const;
    bool isPlayerActionPressed(int playerIdx, const std::string& actionName) const;
    bool isPlayerActionJustPressed(int playerIdx, const std::string& actionName) const;
    bool isPlayerActionJustReleased(int playerIdx, const std::string& actionName) const;
    bool isKeyPressed(int keycode) const;
    float getActionStrength(const std::string& actionName) const;

    bool beginRebind(BindableActionId actionId);
    bool isAwaitingRebind() const { return rebindActive; }
    void cancelRebind();
    bool consumeCompletedRebind(BindableActionId& actionId);
    void resetBindingsToDefault();

    std::string getBindingDisplayText(BindableActionId actionId) const;
    std::string getBindingDisplayText(const std::string& actionName) const;
    std::string serializeBindingToken(BindableActionId actionId, BindingSlot slot) const;
    bool deserializeBindingToken(const std::string& actionName, BindingSlot slot, const std::string& token);

    static const char* getBindableActionName(BindableActionId actionId);
    static bool tryParseBindableAction(const std::string& actionName, BindableActionId& out);

private:
    InputState state;
    InputState lastState;
    InputState playerStates[2];
    InputState lastPlayerStates[2];
    bool lastPointerPrimaryDown = false;
    bool lastPlayerPrimaryDown[2] = {false, false};
    bool lastPlayerSecondaryDown[2] = {false, false};
    bool lastKpadIrActive = false;
    bool irOwnsSharedCursor = false;
    Vec2 lastKpadIrPos = {640.0f, 360.0f};
    bool hasFilteredKpadIr = false;
    Vec2 filteredKpadIrPos = {640.0f, 360.0f};
    bool lastTouchActive = false;
    Vec2 filteredTouchPos = {640.0f, 360.0f};
    bool pendingTouchTap = false;
    Vec2 pendingTouchTapPos = {640.0f, 360.0f};
    bool pointerControls = false;
    bool dualPlayerMode = false;
    bool tvControllerConnected = false;
    std::string tvControllerLabel = "None";
    float cursorSpeed = 800.0f;
    float analogDeadzone = 0.18f;
    SDL_GameController* controller = nullptr;
    SDL_GameController* tvSdlController = nullptr;

    std::array<BindingPair, kBindableActionCount> bindings = {};
    std::array<BindingPair, kBindableActionCount> defaultBindings = {};

    bool rebindActive = false;
    BindableActionId rebindAction = BindableActionId::UI_ACCEPT;
    bool rebindCompleted = false;
    BindableActionId completedRebindAction = BindableActionId::UI_ACCEPT;

    bool bindingPressed(const InputBindingSpec& binding,
                        const Uint8* kb,
                        uint32_t mouseState,
                        SDL_GameController* attachedController,
                        float axisThreshold) const;
    void applyBindableAction(BindableActionId actionId,
                             Action runtimeAction,
                             const Uint8* kb,
                             uint32_t mouseState,
                             SDL_GameController* attachedController,
                             float axisThreshold);
    void assignBindingWithSwap(BindableActionId actionId, BindingSlot slot, const InputBindingSpec& newBinding);
    static std::string formatBindingDisplay(const InputBindingSpec& binding);
    static std::string serializeBinding(const InputBindingSpec& binding);
    static bool deserializeBinding(const std::string& token, InputBindingSpec& out);
    static bool tryParseRuntimeAction(const std::string& actionName, Action& out);
};
