#pragma once

#include <string>
#include <vector>
#include <functional>
#include "../core/sequence.h"
#include "../audio/audio_engine.h"
#include "../math/math.h"
#include "ui_renderer.h"

// =========================================================
// DialogueBox — порт Dialogue.gd (диалог дилера)
// Показывает текст с эффектом печатной машинки.
// =========================================================
class DialogueBox {
public:
    UIRenderer* ui    = nullptr;
    AudioEngine* audio = nullptr;

    // SFX
    int sfx_click    = -1;
    int sfx_clickLow = -1;  // для dealerLowPitched

    // Состояние
    std::string currentText;
    int  visibleChars = 0;
    bool visible      = false;
    bool looping      = false;
    bool dealerLowPitched = false;
    bool scaling      = false;  // для широких фраз (финальные диалоги)

    // Позиция и размер панели
    int panelX = 80, panelY = 580, panelW = 1120, panelH = 100;
    Vec2 rootPos = {0.0f, 0.0f};
    float textScale = 2.0f;

    // Параметры тайпинга
    float incrementDelay = 0.05f;
    float elapsed = 0;

    // Таймер показа (для ShowText_ForDuration)
    float showTimer    = -1;  // -1 = бесконечно
    float showElapsed  = 0;

    Sequence currentSeq;

    void init(UIRenderer* r, AudioEngine* a) {
        ui = r; audio = a;
    }

    void loadSFX(AudioEngine& aud) {
        sfx_click    = aud.loadSFX("content/audio/click_normal.wav");
        sfx_clickLow = aud.loadSFX("content/audio/click_low.wav");
    }

    // -------------------------------------------------------
    // Аналог ShowText_ForDuration
    // -------------------------------------------------------
    void showForDuration(const std::string& text, float duration) {
        show(text);
        showTimer   = duration;
        showElapsed = 0;
    }

    // -------------------------------------------------------
    // Аналог ShowText_Forever
    // -------------------------------------------------------
    void showForever(const std::string& text) {
        show(text);
        showTimer = -1;
    }

    // -------------------------------------------------------
    // Аналог HideText
    // -------------------------------------------------------
    void hide() {
        visible = false;
        looping = false;
        currentText.clear();
        visibleChars = 0;
        showTimer    = -1;
    }

    // -------------------------------------------------------
    // update — вызывается каждый кадр
    // -------------------------------------------------------
    void process(float dt) {
        if (!visible) return;

        // Тайпинг: инкремент видимых символов
        if (looping && visibleChars < (int)currentText.size()) {
            elapsed += dt;
            if (elapsed >= incrementDelay) {
                elapsed -= incrementDelay;
                visibleChars++;
                // Звук клика
                if (audio) {
                    int sfx = dealerLowPitched ? sfx_clickLow : sfx_click;
                    audio->playSFX(sfx);
                }
                if (visibleChars >= (int)currentText.size()) {
                    looping = false;
                }
            }
        }

        // Таймер скрытия
        if (showTimer > 0) {
            showElapsed += dt;
            if (showElapsed >= showTimer) {
                hide();
            }
        }
    }

    // -------------------------------------------------------
    // render — вызывается из HUD-слоя
    // -------------------------------------------------------
    void render() {
        if (!visible || !ui) return;

        // Фон-панель
        SDL_Color fill   = {10, 8, 6, 190};
        SDL_Color border = {180, 160, 120, 255};
        const int px = panelX + (int)rootPos.x;
        const int py = panelY + (int)rootPos.y;
        ui->drawPanel(px, py, panelW, panelH, fill, border);

        // Текст с тайпингом
        SDL_Color textCol = {220, 210, 190, 255};
        if (dealerLowPitched) textCol = {150, 220, 150, 255};

        ui->drawTextTyping(currentText,
            px + 16, py + (panelH - (int)(8 * textScale)) / 2,
            visibleChars,
            textScale, textCol);
    }

private:
    void show(const std::string& text) {
        visible       = true;
        looping       = true;
        currentText   = text;
        visibleChars  = 0;
        elapsed       = 0;
        showElapsed   = 0;
    }
};

// =========================================================
// DecisionText — "SHOOT DEALER" / "SHOOT SELF" подсказки
// Аналог DecisionTextManager.gd / shooting_decision_text.gd
// =========================================================
class DecisionText {
public:
    UIRenderer* ui = nullptr;

    bool visible     = false;
    bool sawedOff    = false;  // если пила — "x2 DMG"

    int x = 540, y = 30;
    float scale = 2.5f;

    void init(UIRenderer* r) { ui = r; }

    void show(bool isSawed) { visible = true; sawedOff = isSawed; }
    void hide()             { visible = false; }

    void render() {
        if (!visible || !ui) return;

        SDL_Color colSelf   = {80, 160, 255, 255};  // синий — безопасно?
        SDL_Color colDealer = {255, 80,  80, 255};  // красный — опасно?

        ui->drawButton("SHOOT SELF",
            x - 240, y, 220, 50, false, scale * 0.6f);
        ui->drawButton("SHOOT DEALER",
            x + 20,  y, 240, 50, false, scale * 0.6f);

        if (sawedOff) {
            SDL_Color col = {255, 180, 0, 255};
            ui->drawText("x2 DMG", x + 280, y + 12, 1.5f, col);
        }
    }
};
