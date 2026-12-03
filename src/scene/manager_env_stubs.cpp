// ─── manager_env_stubs.cpp ───────────────────────────────────────────────────
// Phase-3 "platform boundary": definitions that the integrated translated managers
// CALL INTO but whose owning class is not (yet) linked. Without these the manager
// runtime cannot link at all (every manager's init() call graph reaches them).
//
// Two kinds:
//   • Multiplayer (MP) and online leaderboard (Board): this is a single-player port,
//     so these are PERMANENT no-ops. MP::is_server() returns false, which makes the
//     managers take their single-player branches.
//   • FilterController / ControllerManager / Endless / Unlocker / SaveFileManager:
//     TEMPORARY stubs so the graph links for construction validation. Replace each
//     with the real generated .cpp (add to INTEGRATED_GENERATED_SOURCES) or a bridge
//     to the hand-written system when that system is migrated. The stubs are no-ops
//     that never touch `this`, so they are safe to call before migration.
//
// These classes are only ever *called*, never *constructed*, by the factory (they are
// not in INTEGRATED_GENERATED_SOURCES), so only the referenced methods need defining.
#include "core/godot_compat.h"
#include "core/co_task.h"
#include "core/settings_bridge.h"
#include "generated/options_manager.h"
#include "generated/key_rebinding.h"
#include "generated/leaderboard_manager.h"   // class Board
#include "generated/mp.h"                     // class MP
#include "generated/filter_controller.h"      // class FilterController
#include "generated/controller_manager.h"     // class ControllerManager
#include "generated/endless_mode.h"           // class Endless
#include "generated/don_unlock_manager.h"     // class Unlocker
#include "generated/save_file_manager.h"      // class SaveFileManager (generated view)
#include "core/save_file_manager.h"
#include "core/player_state_bridge.h"
#include "generated/round_manager.h"
#include "generated/menu_manager.h"           // class MenuManager (LobbyManager::join_lobby bridge)
#include "generated/player_data.h"            // class PlayerData (Resource view of player state)
#include "gameplay/global_vars.h"             // hand-written authoritative player state

// ── Multiplayer / online leaderboard — single-player port → no-ops ──────────────
bool MP::is_server() { return false; }
void OptionsManager::AdjustLanguage(std::string language) {
    if (settings_bridge::language) settings_bridge::language(language);
}
void Rebinding::GetRebind(Node* parent) {
    if (settings_bridge::rebind) settings_bridge::rebind(parent);
}
void MP::setup_health(int) {}
void MP::_rpc_send_signature() {}
void MP::_rpc_put_down_shotgun() {}
void MP::_rpc_get_health() {}
void MP::_rpc_reset_health_status() {}
// ── Shared PlayerData (the @export "raw" SubResource player-state Resource) ───────
// One instance shared by every manager's PlayerData* @export, mirrored from the
// hand-written authoritative GlobalVars so the translated round flow reads correct
// player state. (Write-back to GlobalVars is TODO when more of the flow is migrated.)
// Built in a -fpermissive TU because PlayerData is a generated type; main.cpp holds it
// opaquely. Returns a heap instance (lives for the process; managers only read it).
PlayerData* makeSharedPlayerDataFromGlobals() {
    static PlayerData data;
    PlayerData* pd = &data;
    const GlobalVars& gv = GlobalVars::get();
    pd->currentBatchIndex = gv.currentBatchIndex;
    pd->hasSignedWaiver = gv.hasSignedWaiver;
    pd->playername = gv.playerName;
    pd->hasReadIntroduction = gv.hasReadIntroduction;
    pd->playerEnteringFromDeath = gv.playerEnteringFromDeath;
    pd->enteringFromTrueDeath = gv.enteringFromTrueDeath;
    pd->cutterDialogueRead = gv.cutterDialogueRead;
    pd->hasReadItemSwapIntroduction = gv.hasReadItemSwapIntroduction;
    pd->hasReadItemDistributionIntro = gv.hasReadItemDistributionIntro;
    pd->hasReadItemDistributionIntro2 = gv.hasReadItemDistributionIntro2;
    pd->testValue = gv.testValue;
    pd->numberOfDialogueRead = gv.numberOfDialogueRead;
    pd->skippingShellDescription = gv.skippingShellDescription;
    pd->indicatorShown = gv.indicatorShown;
    pd->seenHint = gv.seenHint;
    pd->seenGod = gv.seenGod;
    pd->stat_shotsFired = gv.stat_shotsFired;
    pd->stat_shellsEjected = gv.stat_shellsEjected;
    pd->stat_doorsKicked = gv.stat_doorsKicked;
    pd->stat_cigSmoked = gv.stat_cigSmoked;
    pd->stat_beerDrank = gv.stat_beerDrank;
    return pd;
}
void copyPlayerDataToGlobals(const PlayerData* pd) {
    if (!pd) return;
    GlobalVars& gv = GlobalVars::get();
    gv.currentBatchIndex = pd->currentBatchIndex;
    gv.hasSignedWaiver = pd->hasSignedWaiver;
    gv.playerName = pd->playername;
    gv.hasReadIntroduction = pd->hasReadIntroduction;
    gv.playerEnteringFromDeath = pd->playerEnteringFromDeath;
    gv.enteringFromTrueDeath = pd->enteringFromTrueDeath;
    gv.cutterDialogueRead = pd->cutterDialogueRead;
    gv.hasReadItemSwapIntroduction = pd->hasReadItemSwapIntroduction;
    gv.hasReadItemDistributionIntro = pd->hasReadItemDistributionIntro;
    gv.hasReadItemDistributionIntro2 = pd->hasReadItemDistributionIntro2;
    gv.testValue = pd->testValue;
    gv.numberOfDialogueRead = pd->numberOfDialogueRead;
    gv.skippingShellDescription = pd->skippingShellDescription;
    gv.indicatorShown = pd->indicatorShown;
    gv.seenHint = pd->seenHint;
    gv.seenGod = pd->seenGod;
    gv.stat_shotsFired = pd->stat_shotsFired;
    gv.stat_shellsEjected = pd->stat_shellsEjected;
    gv.stat_doorsKicked = pd->stat_doorsKicked;
    gv.stat_cigSmoked = pd->stat_cigSmoked;
    gv.stat_beerDrank = pd->stat_beerDrank;
}
// Opaque accessors so main.cpp can log/verify the shared instance without the type.
bool playerDataHasSignedWaiver(PlayerData* pd) { return pd && pd->hasSignedWaiver; }
int  playerDataBatchIndex(PlayerData* pd) { return pd ? pd->currentBatchIndex : -1; }

void resetPlayerProgress() {
    PlayerData defaults;
    copyPlayerDataToGlobals(&defaults);
    makeSharedPlayerDataFromGlobals();
}

void MenuManager::DisableMenu() {}
