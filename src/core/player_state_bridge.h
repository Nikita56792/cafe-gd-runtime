#pragma once
#include <functional>
class PlayerData;
namespace player_state_bridge {
inline std::function<void()> save;
inline std::function<void()> clear;
}
void copyPlayerDataToGlobals(const PlayerData* data);
void resetPlayerProgress();
