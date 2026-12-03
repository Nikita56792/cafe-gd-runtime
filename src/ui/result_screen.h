#pragma once

#include <string>
#include <functional>
#include "../audio/audio_engine.h"
#include "../input/input_manager.h"
#include "ui_renderer.h"

// =========================================================
// ResultScreen — финальный экран после победы/смерти.
// Показывается между GAME и MENU.
// =========================================================
class ResultScreen {
public:
    UIRenderer*  ui    = nullptr;
    AudioEngine* audio = nullptr;

    bool  visible      = false;
    bool  playerWon    = false;
    float elapsed      = 0.0f;
    float inputDelay   = 0.8f;

    int sfx_confirm = -1;

    std::function<void()> onContinue;

    void init(UIRenderer* renderer, AudioEngine* audioEngine) {
        ui = renderer;
        audio = audioEngine;
    }

    void loadSFX(AudioEngine& aud) {
        sfx_confirm = aud.loadSFX("content/audio/menu_click.wav");
    }

    void show(bool win) {
        visible = true;
        playerWon = win;
        elapsed = 0.0f;
    }

    void hide() { visible = false; }

    void process(float dt) {
        if (!visible) return;
        elapsed += dt;
    }

    void handleInput(const InputState& input) {
        if (!visible || elapsed < inputDelay) return;
        if (input.isJustPressed(ACTION_CONFIRM) || input.isJustPressed(ACTION_BACK)) {
            if (audio) audio->playSFX(sfx_confirm);
            if (onContinue) onContinue();
        }
    }

    void render() {
        if (!visible || !ui) return;

        SDL_Color panelFill = playerWon
            ? SDL_Color{18, 30, 18, 220}
            : SDL_Color{30, 14, 14, 220};
        SDL_Color panelBorder = playerWon
            ? SDL_Color{120, 200, 120, 255}
            : SDL_Color{220, 90, 90, 255};

        SDL_Color titleCol = playerWon
            ? SDL_Color{150, 230, 150, 255}
            : SDL_Color{255, 120, 120, 255};

        const std::string title = playerWon ? "HEAVEN" : "DEATH";
        const std::string subtitle = playerWon
            ? "THE NIGHT IS OVER"
            : "YOUR LUCK RAN OUT";
        const std::string hint = (elapsed >= inputDelay)
            ? "PRESS CONFIRM TO RETURN TO MENU"
            : "...";

        ui->drawPanel(260, 180, 760, 360, panelFill, panelBorder);

        int titleX = 640 - ui->textWidth(title, 4.0f) / 2;
        ui->drawText(title, titleX, 240, 4.0f, titleCol);

        SDL_Color subtitleCol = {210, 200, 180, 255};
        int subX = 640 - ui->textWidth(subtitle, 1.8f) / 2;
        ui->drawText(subtitle, subX, 330, 1.8f, subtitleCol);

        SDL_Color hintCol = {170, 160, 140, 220};
        int hintX = 640 - ui->textWidth(hint, 1.2f) / 2;
        ui->drawText(hint, hintX, 470, 1.2f, hintCol);
    }
};
