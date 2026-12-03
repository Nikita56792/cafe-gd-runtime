#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "../audio/audio_engine.h"
#include "../core/save_file_manager.h"
#include "../core/sequence.h"
#include "../core/settings_bridge.h"
#include "../core/localization.h"
#include "../gameplay/global_vars.h"
#include "../input/input_manager.h"
#include "../scene/autoplay_runtime.h"
#include "../scene/node.h"
#include "ui_renderer.h"
#include "ui_layout.h"

enum class MenuScreen {
    MAIN,
    SUB_OPTIONS,
    AUDIO_VIDEO,
    LANGUAGE,
    CONTROLLER,
    REBIND_CONTROLS,
    CREDITS,
    NONE,
};

struct MenuButtonEntry {
    std::string buttonPath;
    std::string labelPath;
    std::string bracketPath;
    std::function<void()> action;
    bool enabled = true;
};

class MenuManager {
public:
    UIRenderer* ui = nullptr;
    AudioEngine* audio = nullptr;
    NativeSaveFileManager* savefile = nullptr;
    AutoplayRuntime* autoplay = nullptr;
    InputManager* inputManager = nullptr;
    Node* sceneRoot = nullptr;

    std::function<void()> onStartRequested;
    std::function<void()> onStartGame;
    std::function<void()> onStartMultiplayer;
    std::function<void()> onQuit;
    std::function<void()> onSettingsChanged;

    void init(UIRenderer* r, AudioEngine* a, NativeSaveFileManager* saveMgr, AutoplayRuntime* autoplayRuntime, InputManager* inputMgr) {
        ui = r;
        audio = a;
        savefile = saveMgr;
        autoplay = autoplayRuntime;
        inputManager = inputMgr;
        buildButtonTables();
        syncFromGlobalVars();
        controllerActive = settingControllerEnabled;
    }

    void loadSFX(AudioEngine& aud) {
        sfxSelect = aud.loadSFX("content/assets/audio/button_hover.wav");
        sfxClick = aud.loadSFX("content/assets/audio/button press3.wav");
        sfxStart = aud.loadSFX("content/assets/audio/button_start main.wav");
    }

    void bindScene(Node* root, bool isMenuScene) {
        sceneRoot = (isMenuScene ? root : nullptr);
        sceneBound = false;
        baseLabelColors.clear();
        if (!sceneRoot) {
            return;
        }

        rememberEntryLabelColors();
        applyMenuSceneReadyState();
        sceneBound = true;
        show(MenuScreen::MAIN);
        intro();
        resetButtons();
    }

    void resetToMain(bool playSplashIntro = false) {
        buttonsEnabled = true;
        inputLocked = false;
        assigningFocus = false;
        viewingIntro = false;
        introAccum = 0.0f;
        introCounting = false;
        introFinishedByTimer = false;
        skipIntroLatch = false;
        pointerHovering = false;
        rebindFinishing = false;
        rebindFinishTimer = 0.0f;
        activeRebindValuePath.clear();
        if (inputManager) {
            inputManager->cancelRebind();
        }
        currentSeq = Sequence();
        syncFromGlobalVars();
        controllerActive = settingControllerEnabled;
        if (!sceneRoot) {
            return;
        }
        stopPlayerAnimations(pathIntroAnimator());
        if (playSplashIntro) {
            setNodeVisible(pathViewblockerParent(), true);
            show(MenuScreen::MAIN);
            intro();
            resetButtons();
            applyOptionVisuals();
            return;
        }
        setNodeVisible(pathMouseBlocker(), false);
        setNodeVisible(pathViewblockerParent(), true);
        setNodeVisible(pathIntroRatchet(), false);
        setNodeUiColor(pathIntroViewblocker(), {0.0f, 0.0f, 0.0f, 0.0f});
        setNodeUiColor(pathIntroRatchetViewblocker(), {0.0f, 0.0f, 0.0f, 0.0f});
        show(MenuScreen::MAIN);
        resetButtons();
        applyOptionVisuals();
    }

    void process(float dt) {
        currentSeq.update(dt);
        tickRebindFlow(dt);
        if (!sceneBound || !sceneRoot) {
            return;
        }
        tickIntro(dt);
    }

    void handleInput(const InputState& input) {
        if (!sceneBound || !sceneRoot) {
            return;
        }

        if (isRebindBusy()) {
            return;
        }

        if (viewingIntro) {
            if ((input.isJustPressed(ACTION_BACK) || input.isJustPressed(ACTION_EXIT_GAME)) && !skipIntroLatch) {
                skipIntro();
                skipIntroLatch = true;
            }
            return;
        }

        if ((input.isJustPressed(ACTION_BACK) || input.isJustPressed(ACTION_EXIT_GAME)) && failsafed && currentScreen != MenuScreen::MAIN) {
            returnToLastScreen();
            return;
        }

        if (inputLocked || !buttonsEnabled) {
            return;
        }

        std::vector<MenuButtonEntry>& entries = currentEntries();
        if (entries.empty()) {
            return;
        }

        const bool pointerMode = inputManager && inputManager->isPointerControlsEnabled();

        if (pointerMode) {
            setControllerActive(false);
            updatePointerHover(input.cursorPos);
            if (input.pointerPrimaryTriggered) {
                const int idx = std::clamp(selectedIdx, 0, static_cast<int>(entries.size()) - 1);
                if (pointerHovering && entries[idx].enabled && entries[idx].action) {
                    playClick();
                    entries[idx].action();
                }
            }
            return;
        }

        const bool navigationTriggered =
            input.isJustPressed(ACTION_CURSOR_UP) ||
            input.isJustPressed(ACTION_CURSOR_DOWN) ||
            input.isJustPressed(ACTION_CURSOR_LEFT) ||
            input.isJustPressed(ACTION_CURSOR_RIGHT);

        if (input.mouseMoved || input.pointerPrimaryTriggered) {
            setControllerActive(false);
            updatePointerHover(input.cursorPos);
        }

        if (navigationTriggered) {
            setControllerActive(true);
            pointerHovering = false;
        }

        if (controllerActive && input.isJustPressed(ACTION_CURSOR_UP)) {
            moveSelection(ACTION_CURSOR_UP);
        }
        if (controllerActive && input.isJustPressed(ACTION_CURSOR_DOWN)) {
            moveSelection(ACTION_CURSOR_DOWN);
        }
        if (controllerActive && input.isJustPressed(ACTION_CURSOR_LEFT)) {
            moveSelection(ACTION_CURSOR_LEFT);
        }
        if (controllerActive && input.isJustPressed(ACTION_CURSOR_RIGHT)) {
            moveSelection(ACTION_CURSOR_RIGHT);
        }

        if (!controllerActive && input.pointerPrimaryTriggered) {
            const int idx = std::clamp(selectedIdx, 0, static_cast<int>(entries.size()) - 1);
            if (pointerHovering && entries[idx].enabled && entries[idx].action) {
                playClick();
                entries[idx].action();
            }
            return;
        }

        if (controllerActive && input.isJustPressed(ACTION_CONFIRM)) {
            const int idx = std::clamp(selectedIdx, 0, static_cast<int>(entries.size()) - 1);
            if (entries[idx].enabled && entries[idx].action) {
                playClick();
                entries[idx].action();
            }
        }
    }

    bool isViewingIntro() const { return viewingIntro; }
    bool isInputLocked() const { return inputLocked || !buttonsEnabled; }
    bool isPointerHovering() const { return pointerHovering; }

    void render() {
        if (!sceneBound || !sceneRoot) {
            return;
        }
    }

    bool handleMethodCall(const std::string& targetPath, const std::string& methodName, const std::string& argsRaw) {
        (void)argsRaw;
        if (targetPath == "standalone managers/menu manager" && methodName == "ReturnToLastScreen") {
            returnToLastScreen();
            return true;
        }
        return false;
    }

    void returnToLastScreen() {
        if (currentScreen == MenuScreen::NONE) {
            return;
        }
        if (currentScreen == MenuScreen::CREDITS) {
            playAnimation(pathCreditsAnimator(), "RESET", true);
        }
        if (currentScreen == MenuScreen::SUB_OPTIONS) {
            lastScreen = MenuScreen::MAIN;
        }
        if (currentScreen == MenuScreen::REBIND_CONTROLS) {
            lastScreen = MenuScreen::SUB_OPTIONS;
        }
        if (currentScreen == MenuScreen::AUDIO_VIDEO
            || currentScreen == MenuScreen::LANGUAGE
            || currentScreen == MenuScreen::CONTROLLER
            || currentScreen == MenuScreen::REBIND_CONTROLS) {
            notifySettingsChanged();
        }
        show(lastScreen);
        resetButtons();
    }

    void requestLanguage(const std::string& language) { adjustLanguage(language); }
    void requestRebind(Node* parent) {
        if (!parent || parent->get_child_count() < 2) return;
        BindableActionId action;
        Node* label = parent->get_child(1);
        if (!label || !InputManager::tryParseBindableAction(parent->get_child(0)->name, action)) return;
        std::string path = label->name;
        for (Node* ancestor = label->parent; ancestor && ancestor->parent; ancestor = ancestor->parent)
            path = ancestor->name + "/" + path;
        beginRebind(action, path);
    }
private:
    MenuScreen currentScreen = MenuScreen::MAIN;
    MenuScreen lastScreen = MenuScreen::MAIN;

    std::vector<MenuButtonEntry> mainButtons;
    std::vector<MenuButtonEntry> subOptionButtons;
    std::vector<MenuButtonEntry> audioVideoButtons;
    std::vector<MenuButtonEntry> languageButtons;
    std::vector<MenuButtonEntry> controllerButtons;
    std::vector<MenuButtonEntry> rebindingButtons;
    std::vector<MenuButtonEntry> creditsButtons;

    std::vector<std::pair<std::string, Vec4>> baseLabelColors;

    bool sceneBound = false;
    bool buttonsEnabled = true;
    bool inputLocked = false;
    bool viewingIntro = false;
    bool introCounting = false;
    bool introFinishedByTimer = false;
    bool assigningFocus = false;
    bool controllerActive = false;
    bool failsafed = true;
    bool skipIntroLatch = false;
    bool pointerHovering = false;
    bool rebindFinishing = false;
    float introAccum = 0.0f;
    float rebindFinishTimer = 0.0f;
    int selectedIdx = 0;
    std::string activeRebindValuePath;

    float settingVolume = 1.0f;
    bool settingWindowed = false;
    bool settingControllerEnabled = false;
    bool settingColorblind = false;
    bool settingGreyscaleDeath = true;
    bool settingMusicEnabled = true;
    std::string settingLanguage = "EN";

    int sfxSelect = -1;
    int sfxClick = -1;
    int sfxStart = -1;

    Sequence currentSeq;

    static constexpr float kIntroDuration = 9.0f;

    static Vec4 selectedColor() {
        return {0.941176f, 0.858824f, 0.384314f, 1.0f};
    }

    static const char* pathMainScreen() { return "Camera/dialogue UI/menu ui/main screen"; }
    static const char* pathSubOptions() { return "Camera/dialogue UI/menu ui/sub options select"; }
    static const char* pathAudioVideo() { return "Camera/dialogue UI/menu ui/options_audio video"; }
    static const char* pathLanguage() { return "Camera/dialogue UI/menu ui/language"; }
    static const char* pathController() { return "Camera/dialogue UI/menu ui/options_controller"; }
    static const char* pathRebinding() { return "Camera/dialogue UI/menu ui/controller rebinding"; }
    static const char* pathCredits() { return "Camera/dialogue UI/menu ui/credits"; }
    static const char* pathTitle() { return "title"; }
    static const char* pathMouseBlocker() { return "Camera/dialogue UI/menu ui/mouse blocker"; }
    static const char* pathViewblockerParent() { return "Camera/dialogue UI/viewblocker parent"; }
    static const char* pathIntroRatchet() { return "Camera/dialogue UI/viewblocker parent/ratchet"; }
    static const char* pathIntroViewblocker() { return "Camera/dialogue UI/viewblocker parent/viewblocker"; }
    static const char* pathIntroRatchetViewblocker() { return "Camera/dialogue UI/viewblocker parent/ratchet/viewblocker"; }
    static const char* pathVersionLabel() { return "Camera/dialogue UI/menu ui/main screen/version"; }
    static const char* pathLabelCheckUpdate() { return "Camera/dialogue UI/menu ui/main screen/Label_CheckUpdate"; }
    static const char* pathControlNewVersion() { return "Camera/dialogue UI/menu ui/Control_NewVersion"; }
    static const char* pathGithubIcon() { return "Camera/dialogue UI/menu ui/main screen/github icon"; }
    static const char* pathTrueButtonGithub() { return "Camera/dialogue UI/menu ui/main screen/true button_github"; }
    static const char* pathDiscordIcon() { return "Camera/dialogue UI/menu ui/main screen/discord icon"; }
    static const char* pathTrueButtonDiscord() { return "Camera/dialogue UI/menu ui/main screen/true button_discord"; }
    static const char* pathBracketDiscord() { return "Camera/dialogue UI/menu ui/main screen/bracket selection_discord"; }
    static const char* pathSubButtonController() { return "Camera/dialogue UI/menu ui/sub options select/button_controller"; }
    static const char* pathSubTrueButtonController() { return "Camera/dialogue UI/menu ui/sub options select/true button_controller"; }
    static const char* pathSubButtonReturn() { return "Camera/dialogue UI/menu ui/sub options select/button_return"; }
    static const char* pathSubTrueButtonReturn() { return "Camera/dialogue UI/menu ui/sub options select/true button_exit sub options"; }
    static const char* pathControlAndroid() { return "Camera/dialogue UI/menu ui/options_audio video/Control_Android"; }
    static const char* pathControlMaxFps() { return "Camera/dialogue UI/menu ui/options_audio video/Control_MaxFPS"; }
    static const char* pathCheckboxEnvFilter() { return "Camera/dialogue UI/menu ui/options_audio video/Checkbox_EnvFilter"; }
    static const char* pathTextEnvFilter() { return "Camera/dialogue UI/menu ui/options_audio video/text_env_filter"; }
    static const char* pathTrueButtonFullscreen() { return "Camera/dialogue UI/menu ui/options_audio video/true button_fullscreen"; }
    static const char* pathTrueButtonWindowed() { return "Camera/dialogue UI/menu ui/options_audio video/true button_windowed"; }
    static const char* pathBracketFullscreen() { return "Camera/dialogue UI/menu ui/options_audio video/bracket selection_fullscreen"; }
    static const char* pathBracketWindowed() { return "Camera/dialogue UI/menu ui/options_audio video/bracket selection_windowed"; }
    static const char* pathVolumeLabel() { return "Camera/dialogue UI/menu ui/options_audio video/option master vol/ui_master volume text"; }
    static const char* pathVinylAnimator() { return "Camera/dialogue UI/menu ui/options_audio video/option vinyl/animator_vinyl"; }
    static const char* pathCreditsAnimator() { return "Camera/dialogue UI/animator_credits"; }
    static const char* pathIntroAnimator() { return "animator_intro"; }
    static const char* pathWaterfall1() { return "shell waterfall2/AnimationPlayer"; }
    static const char* pathWaterfall2() { return "shell waterfall4/AnimationPlayer"; }
    static const char* pathMonitorFullscreen() { return "Camera/dialogue UI/menu ui/options_audio video/option monitor_fullscreen"; }
    static const char* pathMonitorWindowed() { return "Camera/dialogue UI/menu ui/options_audio video/option monitor_windowed"; }
    static const char* pathCheckmarkColorblind() { return "Camera/dialogue UI/menu ui/options_audio video/checkmark_colorblind"; }
    static const char* pathCheckmarkGreyscale() { return "Camera/dialogue UI/menu ui/options_audio video/checkmark_greyscale"; }
    static const char* pathControllerDevice() { return "Camera/dialogue UI/menu ui/options_controller/device controller"; }
    static const char* pathMouseDevice() { return "Camera/dialogue UI/menu ui/options_controller/device mouse"; }

    Node* getNode(const std::string& path) const {
        return (sceneRoot ? sceneRoot->getNode(path) : nullptr);
    }

    static bool isUiNodeVisible(Node* node) {
        if (!node || !node->visible) {
            return false;
        }
        Node* current = node->parent;
        while (current) {
            if (!current->visible) {
                return false;
            }
            current = current->parent;
        }
        return true;
    }

    static Vec2 uiCenter(const Node* node) {
        if (!node) {
            return {0.0f, 0.0f};
        }
        const UiWorldRect worldRect = uiWorldRect(node);
        return {
            (worldRect.left + worldRect.right) * 0.5f,
            (worldRect.top + worldRect.bottom) * 0.5f,
        };
    }

    void setNodeVisible(const std::string& path, bool visible) {
        if (Node* node = getNode(path)) {
            node->setVisible(visible);
        }
    }

    void setNodeAlpha(const std::string& path, float alpha) {
        if (Node* node = getNode(path)) {
            node->setModulateAlpha(std::clamp(alpha, 0.0f, 1.0f));
        }
    }

    void setNodeUiColor(const std::string& path, const Vec4& color) {
        if (Node* node = getNode(path)) {
            node->ui.color = color;
        }
    }

    void setLabelText(const std::string& path, const std::string& text) {
        if (Node* node = getNode(path)) {
            node->ui.text = text;
        }
    }

    void setLabelColor(const std::string& path, const Vec4& color) {
        if (Node* node = getNode(path)) {
            node->ui.fontColor = color;
        }
    }

    void setNodeTexture(const std::string& path, const std::string& texturePath) {
        if (Node* node = getNode(path)) {
            node->texture = nullptr;
            node->ui.texturePath = texturePath;
        }
    }

    void rememberLabelColor(const std::string& path) {
        if (path.empty()) {
            return;
        }
        if (std::any_of(baseLabelColors.begin(), baseLabelColors.end(), [&](const auto& entry) { return entry.first == path; })) {
            return;
        }
        if (Node* node = getNode(path)) {
            baseLabelColors.push_back({path, node->ui.fontColor});
        }
    }

    void restoreBaseLabelColors() {
        for (const auto& entry : baseLabelColors) {
            setLabelColor(entry.first, entry.second);
        }
    }

    void rememberEntryLabelColors() {
        for (const auto& entry : mainButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : subOptionButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : audioVideoButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : languageButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : controllerButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : rebindingButtons) rememberLabelColor(entry.labelPath);
        for (const auto& entry : creditsButtons) rememberLabelColor(entry.labelPath);
        rememberLabelColor(pathVersionLabel());
        rememberLabelColor(pathVolumeLabel());
    }

    void applyMenuSceneReadyState() {
        setNodeVisible(pathViewblockerParent(), true);
        setNodeVisible(pathLabelCheckUpdate(), false);
        setNodeVisible(pathControlNewVersion(), false);
        // Wii U console cleanup: hide bottom-right web/channel icons, PC/Android options,
        // display mode monitors, FPS cap selector, and the Controller sub-options section.
        setNodeVisible(pathGithubIcon(), false);
        setNodeVisible(pathTrueButtonGithub(), false);
        setNodeVisible(pathDiscordIcon(), false);
        setNodeVisible(pathTrueButtonDiscord(), false);
        setNodeVisible(pathBracketDiscord(), false);
        setNodeVisible(pathSubButtonController(), false);
        setNodeVisible(pathSubTrueButtonController(), false);
        setNodeVisible(pathController(), false);
        setNodeVisible(pathRebinding(), false);
        if (Node* subReturnLabel = getNode(pathSubButtonReturn())) {
            subReturnLabel->ui.animOffset2D.y = -25.0f;
        }
        if (Node* subReturnButton = getNode(pathSubTrueButtonReturn())) {
            subReturnButton->ui.animOffset2D.y = -25.0f;
        }
        setNodeVisible(pathMonitorFullscreen(), false);
        setNodeVisible(pathMonitorWindowed(), false);
        setNodeVisible(pathTrueButtonFullscreen(), false);
        setNodeVisible(pathTrueButtonWindowed(), false);
        setNodeVisible(pathBracketFullscreen(), false);
        setNodeVisible(pathBracketWindowed(), false);
        setNodeVisible(pathControlMaxFps(), false);
        setNodeVisible(pathCheckboxEnvFilter(), false);
        setNodeVisible(pathTextEnvFilter(), false);
        setNodeVisible(pathControlAndroid(), false);
        setLabelText(pathVersionLabel(), GlobalVars::VERSION);
        syncFromGlobalVars();
        controllerActive = settingControllerEnabled;
        pointerHovering = false;
        applyOptionVisuals();
        refreshRebindDisplay();
        playAnimation(pathWaterfall1(), "main action", false);
        playAnimation(pathWaterfall2(), "main action", false);
        hideAllNavigationBrackets();
        setNodeVisible(pathMouseBlocker(), true);
    }

    void syncFromGlobalVars() {
        GlobalVars& gv = GlobalVars::get();
        settingMusicEnabled = gv.musicEnabled;
        settingVolume = std::clamp(gv.volumeMusic, 0.0f, 1.0f);
        settingColorblind = gv.colorblind;
        settingControllerEnabled = gv.usingController;
        settingGreyscaleDeath = gv.greyscaleDeath;
        settingWindowed = gv.windowed;
        settingLanguage = gv.language.empty() ? "EN" : gv.language;
    }

    void applyStateToGlobals() {
        GlobalVars& gv = GlobalVars::get();
        gv.musicEnabled = settingMusicEnabled;
        gv.volumeMusic = settingVolume;
        gv.volumeSFX = settingVolume;
        gv.colorblind = settingColorblind;
        gv.usingController = settingControllerEnabled;
        gv.greyscaleDeath = settingGreyscaleDeath;
        gv.windowed = settingWindowed;
        gv.language = settingLanguage.empty() ? "EN" : settingLanguage;
        if (audio) {
            audio->setMasterVolume(settingMusicEnabled ? settingVolume : 0.0f);
        }
    }

    void notifySettingsChanged() {
        applyStateToGlobals();
        if (onSettingsChanged) {
            onSettingsChanged();
        }
    }

    void hideAllNavigationBrackets() {
        for (const auto& entry : audioVideoButtons) {
            if (!entry.bracketPath.empty()) setNodeVisible(entry.bracketPath, false);
        }
        for (const auto& entry : controllerButtons) {
            if (!entry.bracketPath.empty()) setNodeVisible(entry.bracketPath, false);
        }
        for (const auto& entry : mainButtons) {
            if (!entry.bracketPath.empty()) setNodeVisible(entry.bracketPath, false);
        }
    }

    void applySelectionVisuals() {
        if (!sceneBound || !sceneRoot) {
            return;
        }
        restoreBaseLabelColors();
        hideAllNavigationBrackets();

        std::vector<MenuButtonEntry>& entries = currentEntries();
        if (entries.empty()) {
            return;
        }
        selectedIdx = std::clamp(selectedIdx, 0, static_cast<int>(entries.size()) - 1);
        if (!controllerActive && !pointerHovering) {
            return;
        }
        const MenuButtonEntry& entry = entries[static_cast<std::size_t>(selectedIdx)];
        if (!entry.labelPath.empty()) {
            setLabelColor(entry.labelPath, selectedColor());
        }
        if (controllerActive && !entry.bracketPath.empty()) {
            setNodeVisible(entry.bracketPath, true);
        }
    }

    void applyOptionVisuals() {
        setLabelText(pathVersionLabel(), GlobalVars::VERSION);
        setLabelText(pathVolumeLabel(), std::to_string(static_cast<int>(std::lround(settingVolume * 100.0f))) + "%");
        setNodeVisible(pathCheckmarkColorblind(), true);
        setNodeVisible(pathCheckmarkGreyscale(), true);
        setNodeTexture(pathCheckmarkColorblind(), settingColorblind ? "misc/checkmark_active2.png" : "misc/checkmark_inactive.png");
        setNodeTexture(pathCheckmarkGreyscale(), settingGreyscaleDeath ? "misc/checkmark_active2.png" : "misc/checkmark_inactive.png");
        setNodeAlpha(pathMonitorFullscreen(), settingWindowed ? 0.5f : 1.0f);
        setNodeAlpha(pathMonitorWindowed(), settingWindowed ? 1.0f : 0.5f);
        setNodeAlpha(pathControllerDevice(), settingControllerEnabled ? 1.0f : 0.5f);
        setNodeAlpha(pathMouseDevice(), settingControllerEnabled ? 0.5f : 1.0f);
        if (autoplay) {
            if (settingMusicEnabled) {
                autoplay->playAnimation(pathVinylAnimator(), "vinyl rotate loop", false);
            } else {
                autoplay->stopPlayerAnimations(pathVinylAnimator());
            }
        }
        applySelectionVisuals();
    }

    void buildButtonTables() {
        mainButtons = {
            {"Camera/dialogue UI/menu ui/main screen/true button_start", "Camera/dialogue UI/menu ui/main screen/button_start", "", [this]() { start(); }, true},
            {"Camera/dialogue UI/menu ui/main screen/true button_multiplayer", "Camera/dialogue UI/menu ui/main screen/button_multiplayer", "", [this]() { startMultiplayer(); }, true},
            {"Camera/dialogue UI/menu ui/main screen/true button_options", "Camera/dialogue UI/menu ui/main screen/button_options", "", [this]() { subOptions(); }, true},
            {"Camera/dialogue UI/menu ui/main screen/true button_credits", "Camera/dialogue UI/menu ui/main screen/button_credits", "", [this]() { credits(); }, true},
            {"Camera/dialogue UI/menu ui/main screen/true button_exit", "Camera/dialogue UI/menu ui/main screen/button_exit", "", [this]() { exit(); }, true},
        };

        subOptionButtons = {
            {"Camera/dialogue UI/menu ui/sub options select/true button_audio video", "Camera/dialogue UI/menu ui/sub options select/button_audio video", "", [this]() { optionsAudioVideo(); }, true},
            {"Camera/dialogue UI/menu ui/sub options select/true button_language", "Camera/dialogue UI/menu ui/sub options select/button_language", "", [this]() { optionsLanguage(); }, true},
            {"Camera/dialogue UI/menu ui/sub options select/true button_exit sub options", "Camera/dialogue UI/menu ui/sub options select/button_return", "", [this]() { returnToLastScreen(); }, true},
        };

        audioVideoButtons = {
            {"Camera/dialogue UI/menu ui/options_audio video/true button_increase", pathVolumeLabel(), "Camera/dialogue UI/menu ui/options_audio video/bracket selection_volume up", [this]() { increaseVol(); }, true},
            {"Camera/dialogue UI/menu ui/options_audio video/true button_decrease", pathVolumeLabel(), "Camera/dialogue UI/menu ui/options_audio video/bracket selection_volume down", [this]() { decreaseVol(); }, true},
            {"Camera/dialogue UI/menu ui/options_audio video/true button_colorblind mode", "Camera/dialogue UI/menu ui/options_audio video/text_color blind mode", "Camera/dialogue UI/menu ui/options_audio video/bracket selection_colorblind mode", [this]() { toggleColorblind(); }, true},
            {"Camera/dialogue UI/menu ui/options_audio video/true button_toggle music", "", "Camera/dialogue UI/menu ui/options_audio video/bracket selection_toggle music", [this]() { toggleMusic(); }, true},
            {"Camera/dialogue UI/menu ui/options_audio video/true button_greyscale death", "Camera/dialogue UI/menu ui/options_audio video/text_greyscale death", "Camera/dialogue UI/menu ui/options_audio video/bracket selection_greyscale death", [this]() { toggleGreyscaleDeath(); }, true},
            {"Camera/dialogue UI/menu ui/options_audio video/true button_return audio video", "Camera/dialogue UI/menu ui/options_audio video/button_exit options", "", [this]() { returnToLastScreen(); }, true},
        };

        languageButtons = {
            {"Camera/dialogue UI/menu ui/language/true button_language english", "Camera/dialogue UI/menu ui/language/button_language english", "", [this]() { adjustLanguage("EN"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language estonia", "Camera/dialogue UI/menu ui/language/button_language estonia", "", [this]() { adjustLanguage("EE"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language french", "Camera/dialogue UI/menu ui/language/button_language french", "", [this]() { adjustLanguage("FR"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language spanish", "Camera/dialogue UI/menu ui/language/button_language spanish", "", [this]() { adjustLanguage("ES"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language spanish (latin america)", "Camera/dialogue UI/menu ui/language/button_language spanish (latin america)", "", [this]() { adjustLanguage("ES LATAM"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language italian", "Camera/dialogue UI/menu ui/language/button_language italian", "", [this]() { adjustLanguage("IT"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language german", "Camera/dialogue UI/menu ui/language/button_language german", "", [this]() { adjustLanguage("DE"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language portuguese (brazil)", "Camera/dialogue UI/menu ui/language/button_language portuguese (brazil)", "", [this]() { adjustLanguage("BR"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language portuguese (portugal)", "Camera/dialogue UI/menu ui/language/button_language portuguese (portugal)", "", [this]() { adjustLanguage("PT"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language chinese (simplified)", "Camera/dialogue UI/menu ui/language/button_language chinese (simplified)", "", [this]() { adjustLanguage("ZHS"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language chinese (traditional)", "Camera/dialogue UI/menu ui/language/button_language chinese (traditional)", "", [this]() { adjustLanguage("ZHT"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language japanese", "Camera/dialogue UI/menu ui/language/button_language japanese", "", [this]() { adjustLanguage("JA"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language korean", "Camera/dialogue UI/menu ui/language/button_language korean", "", [this]() { adjustLanguage("KO"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language russian", "Camera/dialogue UI/menu ui/language/button_language russian", "", [this]() { adjustLanguage("RU"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language ukranian", "Camera/dialogue UI/menu ui/language/button_language ukranian", "", [this]() { adjustLanguage("UA"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language turkish", "Camera/dialogue UI/menu ui/language/button_language turkish", "", [this]() { adjustLanguage("TR"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language polish", "Camera/dialogue UI/menu ui/language/button_language polish", "", [this]() { adjustLanguage("PL"); }, true},
            {"Camera/dialogue UI/menu ui/language/true button_language return", "Camera/dialogue UI/menu ui/language/button_language return", "", [this]() { returnToLastScreen(); }, true},
        };

        controllerButtons = {
            {"Camera/dialogue UI/menu ui/options_controller/true button_controller enable", "Camera/dialogue UI/menu ui/options_controller/select device", "Camera/dialogue UI/menu ui/options_controller/bracket selection_controller", [this]() { controllerEnable(); }, true},
            {"Camera/dialogue UI/menu ui/options_controller/true button_mouse enable", "Camera/dialogue UI/menu ui/options_controller/select device", "Camera/dialogue UI/menu ui/options_controller/bracket selection_mouse", [this]() { controllerDisable(); }, true},
            {"Camera/dialogue UI/menu ui/options_controller/true button_rebinding", "Camera/dialogue UI/menu ui/options_controller/rebind controls", "", [this]() { rebindControls(); }, true},
            {"Camera/dialogue UI/menu ui/options_controller/true button_return options controller", "Camera/dialogue UI/menu ui/options_controller/button exit options controller", "", [this]() { returnToLastScreen(); }, true},
        };

        rebindingButtons = {
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind nav up", "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate up/ui_up", "", [this]() { beginRebind(BindableActionId::UI_UP, "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate up/ui_up active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind nav down", "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate down/ui_down", "", [this]() { beginRebind(BindableActionId::UI_DOWN, "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate down/ui_down active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind nav left", "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate left/ui_left", "", [this]() { beginRebind(BindableActionId::UI_LEFT, "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate left/ui_left active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind nav right", "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate right/ui_right", "", [this]() { beginRebind(BindableActionId::UI_RIGHT, "Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate right/ui_right active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind select", "Camera/dialogue UI/menu ui/controller rebinding/rebind_select/ui_accept", "", [this]() { beginRebind(BindableActionId::UI_ACCEPT, "Camera/dialogue UI/menu ui/controller rebinding/rebind_select/ui_accept active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind restart", "Camera/dialogue UI/menu ui/controller rebinding/rebind_restart/reset", "", [this]() { beginRebind(BindableActionId::RESET, "Camera/dialogue UI/menu ui/controller rebinding/rebind_restart/reset active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind back", "Camera/dialogue UI/menu ui/controller rebinding/rebind_back/ui_cancel", "", [this]() { beginRebind(BindableActionId::UI_CANCEL, "Camera/dialogue UI/menu ui/controller rebinding/rebind_back/ui_cancel active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_rebind exit", "Camera/dialogue UI/menu ui/controller rebinding/rebind_exit/exit game", "", [this]() { beginRebind(BindableActionId::EXIT_GAME, "Camera/dialogue UI/menu ui/controller rebinding/rebind_exit/exit game active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_free look toggle", "Camera/dialogue UI/menu ui/controller rebinding/rebind_free look toggle/free look toggle", "", [this]() { beginRebind(BindableActionId::FREE_LOOK_TOGGLE, "Camera/dialogue UI/menu ui/controller rebinding/rebind_free look toggle/free look toggle active key"); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_reset keybinds", "Camera/dialogue UI/menu ui/controller rebinding/reset keybinds", "", [this]() { resetControls(); }, true},
            {"Camera/dialogue UI/menu ui/controller rebinding/true button_return keybinding", "Camera/dialogue UI/menu ui/controller rebinding/return rebinidng", "", [this]() { returnToLastScreen(); }, true},
        };

        creditsButtons = {
            {"Camera/dialogue UI/menu ui/credits/true button_return credits", "Camera/dialogue UI/menu ui/credits/button_exit credits", "", [this]() { returnToLastScreen(); }, true},
        };
    }

    std::vector<MenuButtonEntry>& currentEntries() {
        switch (currentScreen) {
            case MenuScreen::MAIN: return mainButtons;
            case MenuScreen::SUB_OPTIONS: return subOptionButtons;
            case MenuScreen::AUDIO_VIDEO: return audioVideoButtons;
            case MenuScreen::LANGUAGE: return languageButtons;
            case MenuScreen::CONTROLLER: return controllerButtons;
            case MenuScreen::REBIND_CONTROLS: return rebindingButtons;
            case MenuScreen::CREDITS: return creditsButtons;
            case MenuScreen::NONE: break;
        }
        return mainButtons;
    }

    const char* rootPathForScreen(MenuScreen screen) const {
        switch (screen) {
            case MenuScreen::MAIN: return pathMainScreen();
            case MenuScreen::SUB_OPTIONS: return pathSubOptions();
            case MenuScreen::AUDIO_VIDEO: return pathAudioVideo();
            case MenuScreen::LANGUAGE: return pathLanguage();
            case MenuScreen::CONTROLLER: return pathController();
            case MenuScreen::REBIND_CONTROLS: return pathRebinding();
            case MenuScreen::CREDITS: return pathCredits();
            case MenuScreen::NONE: break;
        }
        return "";
    }

    const char* defaultFocusPath(MenuScreen screen) const {
        switch (screen) {
            case MenuScreen::MAIN: return "Camera/dialogue UI/menu ui/main screen/true button_start";
            case MenuScreen::SUB_OPTIONS: return "Camera/dialogue UI/menu ui/sub options select/true button_audio video";
            case MenuScreen::AUDIO_VIDEO: return "Camera/dialogue UI/menu ui/options_audio video/true button_return audio video";
            case MenuScreen::LANGUAGE: return "Camera/dialogue UI/menu ui/language/true button_language english";
            case MenuScreen::CONTROLLER: return "Camera/dialogue UI/menu ui/options_controller/true button_return options controller";
            case MenuScreen::REBIND_CONTROLS: return "Camera/dialogue UI/menu ui/controller rebinding/true button_return keybinding";
            case MenuScreen::CREDITS: return "Camera/dialogue UI/menu ui/credits/true button_return credits";
            case MenuScreen::NONE: break;
        }
        return "";
    }

    int defaultSelectionIndex(MenuScreen screen) {
        std::vector<MenuButtonEntry>& entries = currentEntriesFor(screen);
        const std::string focusPath = defaultFocusPath(screen);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].buttonPath == focusPath) {
                return static_cast<int>(i);
            }
        }
        return entries.empty() ? 0 : 0;
    }

    std::vector<MenuButtonEntry>& currentEntriesFor(MenuScreen screen) {
        switch (screen) {
            case MenuScreen::MAIN: return mainButtons;
            case MenuScreen::SUB_OPTIONS: return subOptionButtons;
            case MenuScreen::AUDIO_VIDEO: return audioVideoButtons;
            case MenuScreen::LANGUAGE: return languageButtons;
            case MenuScreen::CONTROLLER: return controllerButtons;
            case MenuScreen::REBIND_CONTROLS: return rebindingButtons;
            case MenuScreen::CREDITS: return creditsButtons;
            case MenuScreen::NONE: break;
        }
        return mainButtons;
    }

    void show(MenuScreen what) {
        lastScreen = currentScreen;
        currentScreen = what;

        setNodeVisible(pathMainScreen(), false);
        setNodeVisible(pathSubOptions(), false);
        setNodeVisible(pathAudioVideo(), false);
        setNodeVisible(pathLanguage(), false);
        setNodeVisible(pathController(), false);
        setNodeVisible(pathRebinding(), false);
        setNodeVisible(pathCredits(), false);
        setNodeVisible(pathTitle(), what == MenuScreen::MAIN || what == MenuScreen::SUB_OPTIONS);
        setNodeVisible(rootPathForScreen(what), true);

        if (what == MenuScreen::CREDITS) {
            playAnimation(pathCreditsAnimator(), "RESET", true);
            playAnimation(pathCreditsAnimator(), "show credits", true);
        }

        pointerHovering = false;
        selectedIdx = defaultSelectionIndex(what);
        applySelectionVisuals();
    }

    void intro() {
        viewingIntro = true;
        introAccum = 0.0f;
        introCounting = true;
        introFinishedByTimer = false;
        skipIntroLatch = false;
        setNodeVisible(pathMouseBlocker(), true);
        playAnimation(pathIntroAnimator(), "splash screen", true);
    }

    void skipIntro() {
        introCounting = false;
        stopPlayerAnimations(pathIntroAnimator());
        playAnimation(pathIntroAnimator(), "skip intro", true);
        finishIntro();
    }

    void finishIntro() {
        viewingIntro = false;
        introCounting = false;
        setNodeVisible(pathMouseBlocker(), false);
        setNodeVisible(pathIntroRatchet(), false);
        setNodeUiColor(pathIntroViewblocker(), {0.0f, 0.0f, 0.0f, 0.0f});
        setNodeUiColor(pathIntroRatchetViewblocker(), {0.0f, 0.0f, 0.0f, 0.0f});
        assigningFocus = true;
        pointerHovering = false;
        applySelectionVisuals();
    }

    void tickIntro(float dt) {
        if (!introCounting) {
            return;
        }
        introAccum += dt;
        if (introAccum > kIntroDuration && !introFinishedByTimer) {
            finishIntro();
            introFinishedByTimer = true;
        }
    }

    void buttons(bool state) {
        buttonsEnabled = state;
        if (!state) {
            hideAllNavigationBrackets();
        } else {
            applySelectionVisuals();
        }
    }

    void resetButtons() {
        selectedIdx = defaultSelectionIndex(currentScreen);
        pointerHovering = false;
        applySelectionVisuals();
    }

    void moveSelection(Action direction) {
        std::vector<MenuButtonEntry>& entries = currentEntries();
        if (entries.empty()) {
            return;
        }
        pointerHovering = false;
        selectedIdx = std::clamp(selectedIdx, 0, static_cast<int>(entries.size()) - 1);
        const Node* currentButton = getNode(entries[static_cast<std::size_t>(selectedIdx)].buttonPath);
        const Vec2 currentCenter = uiCenter(currentButton);

        int bestIndex = -1;
        float bestPrimary = std::numeric_limits<float>::max();
        float bestSecondary = std::numeric_limits<float>::max();

        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (static_cast<int>(i) == selectedIdx) {
                continue;
            }
            Node* candidate = getNode(entries[i].buttonPath);
            if (!isUiNodeVisible(candidate)) {
                continue;
            }
            const Vec2 center = uiCenter(candidate);
            const float dx = center.x - currentCenter.x;
            const float dy = center.y - currentCenter.y;
            float primary = 0.0f;
            float secondary = 0.0f;
            bool valid = false;

            switch (direction) {
                case ACTION_CURSOR_UP:
                    valid = (dy < -1.0f);
                    primary = -dy;
                    secondary = std::fabs(dx);
                    break;
                case ACTION_CURSOR_DOWN:
                    valid = (dy > 1.0f);
                    primary = dy;
                    secondary = std::fabs(dx);
                    break;
                case ACTION_CURSOR_LEFT:
                    valid = (dx < -1.0f);
                    primary = -dx;
                    secondary = std::fabs(dy);
                    break;
                case ACTION_CURSOR_RIGHT:
                    valid = (dx > 1.0f);
                    primary = dx;
                    secondary = std::fabs(dy);
                    break;
                default:
                    break;
            }

            if (!valid) {
                continue;
            }

            if (primary < bestPrimary || (std::fabs(primary - bestPrimary) <= 0.001f && secondary < bestSecondary)) {
                bestPrimary = primary;
                bestSecondary = secondary;
                bestIndex = static_cast<int>(i);
            }
        }

        if (bestIndex < 0) {
            if (direction == ACTION_CURSOR_UP || direction == ACTION_CURSOR_LEFT) {
                bestIndex = static_cast<int>(entries.size()) - 1;
            } else if (direction == ACTION_CURSOR_DOWN || direction == ACTION_CURSOR_RIGHT) {
                bestIndex = 0;
            }
        }

        if (bestIndex >= 0 && bestIndex != selectedIdx) {
            selectedIdx = bestIndex;
            playSelect();
            applySelectionVisuals();
        }
    }

    void start() {
        buttons(false);
        resetButtons();
        hideAllScreens();
        setNodeVisible(pathTitle(), false);
        inputLocked = true;
        if (audio) {
            audio->stopMusic(0);
        }
        playAnimation(pathIntroAnimator(), "snap", true);
        stopPlayerAnimations(pathWaterfall1());
        stopPlayerAnimations(pathWaterfall2());
        playStart();
        clearRuntimeSaveState();
        if (onStartRequested) {
            onStartRequested();
        }
        currentSeq = Sequence();
        currentSeq.thenWait(4.0f);
        currentSeq.thenCall([this]() {
            if (onStartGame) {
                onStartGame();
            }
        });
        currentSeq.start();
    }

    void startMultiplayer() {
        buttons(false);
        resetButtons();
        hideAllScreens();
        setNodeVisible(pathTitle(), false);
        inputLocked = true;
        if (audio) {
            audio->stopMusic(0);
        }
        playAnimation(pathIntroAnimator(), "snap", true);
        stopPlayerAnimations(pathWaterfall1());
        stopPlayerAnimations(pathWaterfall2());
        playStart();
        clearRuntimeSaveState();
        currentSeq = Sequence();
        currentSeq.thenWait(4.0f);
        currentSeq.thenCall([this]() {
            if (onStartMultiplayer) {
                onStartMultiplayer();
            }
        });
        currentSeq.start();
    }

    void credits() {
        show(MenuScreen::CREDITS);
        resetButtons();
    }

    void exit() {
        buttons(false);
        resetButtons();
        inputLocked = true;
        if (audio) {
            audio->stopMusic(0);
        }
        playAnimation(pathIntroAnimator(), "snap2", true);
        currentSeq = Sequence();
        currentSeq.thenWait(0.5f);
        currentSeq.thenCall([this]() {
            if (onQuit) {
                onQuit();
            }
        });
        currentSeq.start();
    }

    void disableMenu() {
        buttons(false);
        resetButtons();
        inputLocked = true;
        if (audio) {
            audio->stopMusic(0);
        }
        playAnimation(pathIntroAnimator(), "snap2", true);
    }

    void subOptions() {
        show(MenuScreen::SUB_OPTIONS);
        resetButtons();
    }

    void optionsAudioVideo() {
        show(MenuScreen::AUDIO_VIDEO);
        resetButtons();
    }

    void optionsLanguage() {
        show(MenuScreen::LANGUAGE);
        resetButtons();
    }

    void optionsController() {
        show(MenuScreen::CONTROLLER);
        resetButtons();
    }

    void rebindControls() {
        show(MenuScreen::REBIND_CONTROLS);
        resetButtons();
    }

    void increaseVol() {
        settingVolume = std::min(1.0f, settingVolume + 0.05f);
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void decreaseVol() {
        settingVolume = std::max(0.0f, settingVolume - 0.05f);
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void setWindowed() {
        settingWindowed = true;
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void setFull() {
        settingWindowed = false;
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void controllerEnable() {
        settingControllerEnabled = true;
        setControllerActive(true);
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void controllerDisable() {
        settingControllerEnabled = false;
        setControllerActive(false);
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void toggleMusic() {
        settingMusicEnabled = !settingMusicEnabled;
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void toggleColorblind() {
        settingColorblind = !settingColorblind;
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void toggleGreyscaleDeath() {
        settingGreyscaleDeath = !settingGreyscaleDeath;
        notifySettingsChanged();
        applyOptionVisuals();
    }

    void discordLink() {
        // REQUIRES: platform shell/browser launcher for Discord URL parity.
    }

    void adjustLanguage(const std::string& language) {
        if (!localization::select(language)) return;
        settingLanguage = localization::locale;
        notifySettingsChanged();
        applyOptionVisuals();
        resetButtons();
    }

    void resetControls() {
        if (inputManager) {
            inputManager->resetBindingsToDefault();
        }
        refreshRebindDisplay();
        resetButtons();
    }

    void hideAllScreens() {
        setNodeVisible(pathMainScreen(), false);
        setNodeVisible(pathSubOptions(), false);
        setNodeVisible(pathAudioVideo(), false);
        setNodeVisible(pathLanguage(), false);
        setNodeVisible(pathController(), false);
        setNodeVisible(pathRebinding(), false);
        setNodeVisible(pathCredits(), false);
    }

    void clearRuntimeSaveState() {
        GlobalVars& gv = GlobalVars::get();
        gv.currentBatchIndex = 0;
        gv.hasSignedWaiver = false;
        gv.hasReadIntroduction = false;
        gv.playerEnteringFromDeath = false;
        gv.enteringFromTrueDeath = false;
        gv.cutterDialogueRead = false;
        if (savefile) {
            savefile->clearSave();
        }
    }

    bool isRebindBusy() const {
        return (inputManager && inputManager->isAwaitingRebind()) || rebindFinishing;
    }

    void beginRebind(BindableActionId actionId, const std::string& valueLabelPath) {
        if (!inputManager || valueLabelPath.empty()) {
            return;
        }
        activeRebindValuePath = valueLabelPath;
        inputManager->beginRebind(actionId);
        inputLocked = true;
        failsafed = false;
        pointerHovering = false;
        setNodeVisible(pathMouseBlocker(), true);
        setLabelText(activeRebindValuePath, "PRESS ANY BUTTON REMAP");
        applySelectionVisuals();
    }

    void tickRebindFlow(float dt) {
        if (!inputManager) {
            return;
        }

        BindableActionId completedAction = BindableActionId::UI_ACCEPT;
        if (inputManager->consumeCompletedRebind(completedAction)) {
            (void)completedAction;
            refreshRebindDisplay();
            rebindFinishing = true;
            rebindFinishTimer = 0.1f;
        }

        if (!rebindFinishing) {
            return;
        }

        rebindFinishTimer -= dt;
        if (rebindFinishTimer > 0.0f) {
            return;
        }

        rebindFinishing = false;
        rebindFinishTimer = 0.0f;
        inputLocked = false;
        failsafed = true;
        activeRebindValuePath.clear();
        setNodeVisible(pathMouseBlocker(), false);
        applySelectionVisuals();
    }

    void refreshRebindDisplay() {
        if (!inputManager) {
            return;
        }
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_select/ui_accept active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_ACCEPT));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_back/ui_cancel active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_CANCEL));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate left/ui_left active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_LEFT));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate right/ui_right active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_RIGHT));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate up/ui_up active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_UP));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_navigate down/ui_down active key",
                     inputManager->getBindingDisplayText(BindableActionId::UI_DOWN));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_restart/reset active key",
                     inputManager->getBindingDisplayText(BindableActionId::RESET));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_exit/exit game active key",
                     inputManager->getBindingDisplayText(BindableActionId::EXIT_GAME));
        setLabelText("Camera/dialogue UI/menu ui/controller rebinding/rebind_free look toggle/free look toggle active key",
                     inputManager->getBindingDisplayText(BindableActionId::FREE_LOOK_TOGGLE));
    }

    void setControllerActive(bool active) {
        if (controllerActive == active) {
            return;
        }
        controllerActive = active;
        if (controllerActive) {
            pointerHovering = false;
        }
        applySelectionVisuals();
    }

    bool buttonContainsPoint(Node* node, const Vec2& point) const {
        if (!isUiNodeVisible(node)) {
            return false;
        }
        const UiWorldRect worldRect = uiWorldRect(node);
        const float left = std::min(worldRect.left, worldRect.right);
        const float right = std::max(worldRect.left, worldRect.right);
        const float top = std::min(worldRect.top, worldRect.bottom);
        const float bottom = std::max(worldRect.top, worldRect.bottom);
        if (right - left <= 0.0f || bottom - top <= 0.0f) {
            return false;
        }
        return point.x >= left && point.x <= right && point.y >= top && point.y <= bottom;
    }

    void updatePointerHover(const Vec2& cursorPos) {
        std::vector<MenuButtonEntry>& entries = currentEntries();
        int hovered = -1;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (!entries[i].enabled) {
                continue;
            }
            Node* candidate = getNode(entries[i].buttonPath);
            if (candidate && buttonContainsPoint(candidate, cursorPos)) {
                hovered = static_cast<int>(i);
                break;
            }
        }

        const bool hadHover = pointerHovering;
        if (hovered < 0) {
            pointerHovering = false;
            if (hadHover) {
                applySelectionVisuals();
            }
            return;
        }

        const bool changed = (!hadHover || hovered != selectedIdx);
        selectedIdx = hovered;
        pointerHovering = true;
        if (changed) {
            playSelect();
            applySelectionVisuals();
        }
    }

    void playAnimation(const std::string& playerPath, const std::string& animationName, bool restart) {
        if (autoplay) {
            autoplay->playAnimation(playerPath, animationName, restart);
        }
    }

    void stopPlayerAnimations(const std::string& playerPath) {
        if (autoplay) {
            autoplay->stopPlayerAnimations(playerPath);
        }
    }

    void playSelect() {
        if (audio && sfxSelect >= 0) {
            audio->playSFX(sfxSelect, 1.584893f);
        }
    }

    void playClick() {
        if (audio && sfxClick >= 0) {
            audio->playSFX(sfxClick, 1.008092f);
        }
    }

    void playStart() {
        if (audio && sfxStart >= 0) {
            audio->playSFX(sfxStart, 1.412538f, 0.0f, 0.3f);
        }
    }
};
