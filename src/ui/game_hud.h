#pragma once

#include <string>
#include "ui_renderer.h"
#include "dialogue_box.h"
#include "../gameplay/game_state.h"
#include "../audio/audio_engine.h"
#include "../math/math.h"

// =========================================================
// GameHUD — весь in-game UI, нарисованный через UIRenderer
// HUD не трогает 3D-рендер, работает поверх как 2D-слой
// =========================================================
class GameHUD {
public:
    UIRenderer*  ui     = nullptr;
    AudioEngine* audio  = nullptr;
    GameState*   game   = nullptr;

    DialogueBox  dialogue;
    DecisionText decisionText;

    bool showDecision = false;  // true пока игрок держит дробовик
    Vec2 cursorPos = {640.0f, 360.0f};
    bool showCursor = true;

    // Айтемы игрока (список для отображения слотов)
    // Обновляется каждый тик от GameState
    std::vector<std::string> playerItemSlots;
    std::vector<std::string> dealerItemSlots;

    void init(UIRenderer* r, AudioEngine* a, GameState* g) {
        ui = r; audio = a; game = g;
        dialogue.init(r, a);
        dialogue.loadSFX(*a);
        decisionText.init(r);
    }

    void process(float dt) {
        dialogue.process(dt);

        // Обновляем слоты предметов из GameState
        playerItemSlots = game->items.getPlayerItemNames();
        dealerItemSlots = game->items.getDealerItemNames();

        // Показываем/прячем DecisionText в зависимости от хода
        showDecision = game->awaitingPlayerShot;
        decisionText.show(game->isSawedOff());
        if (!showDecision) decisionText.hide();
    }

    void setCursorPos(const Vec2& p) {
        cursorPos = p;
    }

    // -------------------------------------------------------
    // Главная функция рендера HUD
    // -------------------------------------------------------
    void render() {
        if (!ui || !game) return;

        renderHPBars();
        renderShellCounter();
        renderTurnIndicator();
        renderItemSlots();
        if (showCursor) renderCursor();
        if (showDecision) decisionText.render();
        dialogue.render();
    }

    // Public: the translated-signature phase draws the pointer cursor directly
    // (platform backend for the original's OS mouse cursor).
    void renderCursorPublic() { renderCursor(); }

private:
    // ─── HP дилера (верхняя часть, центр) ───────────────────
    void renderHPBars() {
        int pHP  = game->playerHP();
        int dHP  = game->dealerHP();
        int maxHP = 5;
        if (!game->round.roundArray.empty())
            maxHP = game->round.roundArray[game->round.currentRound].startingHealth;

        // Дилер — вверху экрана, красные сердца
        SDL_Color dealerAlive = {200, 50, 50, 255};
        SDL_Color dealerDead  = {50, 30, 30, 100};
        int dX = 640 - (maxHP * 22) / 2;
        ui->drawHP(dX, 14, dHP, maxHP, dealerAlive, dealerDead);

        // Метка "DEALER"
        SDL_Color lbl = {160, 140, 120, 200};
        ui->drawText("DEALER", dX, 36, 1.0f, lbl);

        // Игрок — внизу экрана, зелёные
        SDL_Color playerAlive = {50, 200, 50, 255};
        SDL_Color playerDead  = {30, 50, 30, 100};
        int pX = 640 - (maxHP * 22) / 2;
        ui->drawHP(pX, 672, pHP, maxHP, playerAlive, playerDead);
        ui->drawText("PLAYER", pX, 654, 1.0f, lbl);
    }

    // ─── Счётчик патронов (справа сверху) ───────────────────
    void renderShellCounter() {
        int remain = game->shellsLeft();
        int live   = game->liveLeft();
        int blank  = game->blankCount();

        // Фон счётчика
        ui->drawPanel(1130, 10, 140, 70,
            {15, 12, 10, 180}, {80, 70, 60, 200});

        SDL_Color colShells = {200, 200, 200, 255};
        SDL_Color colLive   = {220, 60, 60, 255};
        SDL_Color colBlank  = {80, 120, 220, 255};

        ui->drawText(std::to_string(remain) + " SHELLS", 1138, 18, 1.1f, colShells);
        ui->drawText("L:" + std::to_string(live),  1138, 38, 1.0f, colLive);
        ui->drawText("B:" + std::to_string(blank),  1200, 38, 1.0f, colBlank);

        // Пила — оранжевая плашка
        if (game->isSawedOff()) {
            ui->drawPanel(1130, 62, 140, 18,
                {180, 100, 0, 220}, {220, 140, 0, 255});
            SDL_Color sawCol = {255, 240, 200, 255};
            ui->drawText("SAWED OFF x2", 1134, 64, 0.9f, sawCol);
        }
    }

    // ─── Индикатор хода (левый верхний угол) ────────────────
    void renderTurnIndicator() {
        bool playerTurn = game->isPlayerTurn();
        bool dealerTurn = game->isDealerTurn();

        SDL_Color col;
        std::string label;
        if (playerTurn) {
            col = {80, 200, 80, 255};
            label = "YOUR TURN";
        } else if (dealerTurn) {
            col = {200, 80, 80, 255};
            label = "DEALER TURN";
        } else {
            col = {120, 110, 100, 180};
            label = "...";
        }

        ui->drawPanel(10, 10, 160, 32,
            {10, 8, 6, 160}, {60, 55, 50, 200});
        int tw = ui->textWidth(label, 1.2f);
        ui->drawText(label, 10 + (160 - tw)/2, 16, 1.2f, col);
    }

    // ─── Слоты предметов (нижний ряд) ───────────────────────
    void renderItemSlots() {
        int startX = 640 - (int)(playerItemSlots.size() * 90) / 2;
        int y      = 700 - 90;  // чуть выше нижнего края

        for (int i = 0; i < (int)playerItemSlots.size() && i < 8; i++) {
            const std::string& name = playerItemSlots[i];
            const int sx = startX + i * 88;
            const bool hovered =
                cursorPos.x >= sx && cursorPos.x <= sx + 84 &&
                cursorPos.y >= y  && cursorPos.y <= y + 60;

            SDL_Color fill   = {30, 28, 24, 200};
            SDL_Color border = hovered ? SDL_Color{220, 190, 80, 245}
                                       : SDL_Color{100, 90, 70, 220};
            ui->drawPanel(sx, y, 84, 60, fill, border);

            // Первые 6 букв как аббревиатура
            std::string abbr = name.substr(0, std::min((int)name.size(), 6));
            for (auto& ch : abbr) ch = toupper(ch);
            SDL_Color tc = hovered ? SDL_Color{255, 235, 150, 255}
                                   : SDL_Color{200, 190, 160, 255};
            int tw = ui->textWidth(abbr, 1.0f);
            ui->drawText(abbr, sx + (84 - tw)/2, y + 22, 1.0f, tc);
        }

        // Слоты дилера (наверху, меньший размер)
        int dStartX = 640 - (int)(dealerItemSlots.size() * 56) / 2;
        for (int i = 0; i < (int)dealerItemSlots.size() && i < 8; i++) {
            SDL_Color fill   = {28, 20, 20, 180};
            SDL_Color border = {100, 60, 60, 200};
            ui->drawPanel(dStartX + i * 54, 56, 50, 36, fill, border);
            const std::string& name = dealerItemSlots[i];
            std::string abbr = name.substr(0, std::min((int)name.size(), 4));
            for (auto& ch : abbr) ch = toupper(ch);
            SDL_Color tc = {200, 140, 140, 230};
            ui->drawText(abbr, dStartX + i * 54 + 4, 64, 0.9f, tc);
        }
    }

    void renderCursor() {
        if (!ui) return;
        ui->drawCursor(static_cast<int>(cursorPos.x),
                       static_cast<int>(cursorPos.y),
                       SDL_Color{255, 220, 120, 235});
    }
};
