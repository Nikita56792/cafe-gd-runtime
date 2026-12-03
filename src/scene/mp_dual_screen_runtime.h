#pragma once
#include "mp_view_visibility.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "node.h"
#include "special_nodes.h"
#include "autoplay_runtime.h"
#include "cinematic_camera.h"
#include "camera_projection.h"
#include "../core/godot_compat.h"
#include "../core/wiiu_accounts.h"
#include "../input/input_manager.h"
#include "../ui/ui_renderer.h"
#include "../generated/global_variables.h"
#include "../generated/m_p__user_instance_properties.h"
#include "../generated/m_p__user_state_manager.h"
#include "../generated/m_p__camera_manager.h"
#include "../generated/m_p__cursor_manager.h"
#include "../generated/m_p__ingame_lobby_u_i.h"
#include "../generated/m_p__interaction_intermediary.h"
#include "../generated/m_p__lobby_u_i.h"
#include "../generated/m_p__mouse_raycast.h"

namespace mp_runtime {
inline std::function<void(int)> onViewPerspective;

inline MP_UserInstanceProperties* localPlayerProps(int screenIdx) {
    Node* n = GlobalSteam.local_player_props[screenIdx == 1 ? 1 : 0];
    return n ? static_cast<MP_UserInstanceProperties*>(n) : nullptr;
}

inline bool isDualScreenMatchActive(const std::string& activeLayoutName) {
    return activeLayoutName == "mp_main.layout"
        && GlobalSteam.local_dual_screen
        && localPlayerProps(0) != nullptr
        && localPlayerProps(1) != nullptr;
}

// Configure per-screen first-person / third-person visibility for local 2P dual-screen.
//   screenIdx == 0 (TV):      P0 sees own FP + P1's TP
//   screenIdx == 1 (GamePad): P1 sees own FP + P0's TP
// Also ensures in-game pause menu (MP_IngameLobbyUI) only displays on the screen
// of the player who opened it.
inline void applyScreenPerspective(int screenIdx, bool applyViewPoses = true) {
    const int viewer = (screenIdx == 1) ? 1 : 0;
    MP_IngameLobbyUI* pauseUi = nullptr;
    struct CachedPlayerViewNodes {
        Node* root = nullptr;
        Node* fp = nullptr;
        Node* tp = nullptr;
        Node* ui = nullptr;
    };
    static CachedPlayerViewNodes s_viewCache[2]{};
    for (int i = 0; i < 2; ++i) {
        MP_UserInstanceProperties* props = localPlayerProps(i);
        if (!props) continue;
        if (!pauseUi && props->intermediary && props->intermediary->ingame_lobby_ui) {
            pauseUi = props->intermediary->ingame_lobby_ui;
        }
        if (!props->state_manager) continue;
        const bool isViewer = (i == viewer);
        Node* root = props->instance_root;
        auto& vc = s_viewCache[i];
        if (vc.root != root) {
            vc.root = root;
            vc.fp = root ? root->getNode("user first person view") : nullptr;
            vc.tp = root ? root->getNode("user third person view") : nullptr;
            vc.ui = root ? root->getNode("user ui") : nullptr;
        }
        if (vc.fp) vc.fp->viewVisible = isViewer;
        if (vc.tp) vc.tp->viewVisible = !isViewer;
        // The source arrays only list selected UI branches. Viewblockers, death,
        // spectator overlays and prompts also belong exclusively to this viewport.
        if (vc.ui) vc.ui->viewVisible = isViewer;
        auto* sm = props->state_manager;
        for (Node* n : sm->array_inside_obj)  if (n) n->viewVisible = isViewer;
        for (Node* n : sm->array_inside_ui)   if (n) n->viewVisible = isViewer;
        for (Node* n : sm->array_outside_obj) if (n) n->viewVisible = !isViewer;
        for (Node* n : sm->array_outside_ui)  if (n) n->viewVisible = !isViewer;
#if OPENBR_AUTO_PLAY
        static bool loggedPhone[2][2]{};
        Node* fp=root ? root->getNode("user first person view/items/burner phone interactable base") : nullptr;
        Node* detached=root ? root->getNode("user third person view/user detatched meshes/burner phone interactable base2") : nullptr;
        if(!loggedPhone[i][viewer] && fp && detached && fp->is_visible_in_tree() && detached->is_visible_in_tree()) {
            auto drawn=[](Node* n) { if(!n)return false; for(;n;n=n->parent)if(!n->visible || !n->viewVisible)return false;return true; };
            int tp=drawn(detached);
            const std::string hands="user third person view/user hands main parent/user hands secondary parent/";
            for(const char* leaf:{"main parent hand R/hand parent_R_grabbing generic/item visuals parent/mesh_burner phone",
                                 "main parent hand R/hand parent_R_grabbing generic/item visuals parent/burner phone interactable base",
                                 "main parent hand L/hand parent_L_grabbing generic/item visuals parent/mesh_burner phone"})
                tp+=drawn(root->getNode(hands+leaf));
            const int first=drawn(fp);
            WHBLogPrintf("[MP Visual] phone actor=%d viewer=%d FP=%d TP=%d %s",i,viewer,first,tp,
                first==int(isViewer) && tp==int(!isViewer) ? "PASS" : "FAIL");
            loggedPhone[i][viewer]=true;
        }
#endif
    }
    if (pauseUi && pauseUi->ui_parent) {
        if (pauseUi->viewing_ui) {
            pauseUi->ui_parent->viewVisible = (GlobalSteam.pause_owner_screen < 0 || GlobalSteam.pause_owner_screen == viewer);
        } else {
            pauseUi->ui_parent->viewVisible = true;
        }
    }
    if (applyViewPoses && onViewPerspective) onViewPerspective(viewer);
}

// Determine whether a speaker inside a player's `user_instance_main_1` prefab
// is personal/first-person (routed exclusively to TV for P0 or GamePad for P1)
// or shared/world/third-person (played on both TV and GamePad, matching two PCs).
inline bool isPersonalPrefabSpeakerPath(const std::string& path) {
    std::string lower = path;
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (lower.find("_tp_") != std::string::npos || lower.find("thirdperson") != std::string::npos
            || lower.find("third person") != std::string::npos
            || lower.find("speaker_live") != std::string::npos
            || lower.find("speaker_blank") != std::string::npos
            || lower.find("corpse") != std::string::npos
            || lower.find("barrelgrow") != std::string::npos
            || lower.find("bodygrow") != std::string::npos
            || lower.find("speaker_win") != std::string::npos
            || lower.find("speaker_revive") != std::string::npos) {
        return false;
    }
    return lower.find("_fp_") != std::string::npos
        || lower.find("firstperson") != std::string::npos
        || lower.find("first person") != std::string::npos
        || lower.find("glimpse") != std::string::npos
        || lower.find("defib") != std::string::npos
        || lower.find("phone") != std::string::npos
        || lower.find("burner") != std::string::npos
        || lower.find("button") != std::string::npos
        || lower.find("hover") != std::string::npos
        || lower.find("ui") != std::string::npos;
}

inline void resetPerScreenOverrides() {
    GlobalSteam.screen_saturation[0] = -1.0f;
    GlobalSteam.screen_saturation[1] = -1.0f;
    GlobalSteam.screen_brightness[0] = -1.0f;
    GlobalSteam.screen_brightness[1] = -1.0f;
    GlobalSteam.screen_cursor[0] = nullptr;
    GlobalSteam.screen_cursor[1] = nullptr;
    GlobalSteam.screen_cursor_hotspot[0] = {12.0f, 0.0f};
    GlobalSteam.screen_cursor_hotspot[1] = {12.0f, 0.0f};
    GlobalSteam.pause_owner_screen = -1;
    GlobalSteam.intro_split_active = false;
    GlobalSteam.intro_animator_path.clear();
}

// Return the active Camera3D node for TV (screenIdx==0) or DRC (screenIdx==1).
// During intro cinematics, both displays share the street path until the hatch
// and then split along each player's authored `global intro socket <N>` clip so
// neither screen teleports when SwapCamera() hands off to personal cameras.
inline Node* resolveScreenCamera(Node* sceneRoot, int screenIdx) {
    if (Node* cinematic = activeCinematicCamera(sceneRoot)) {
        if (screenIdx == 1 && GlobalSteam.intro_split_active && g_autoplay &&
                !GlobalSteam.intro_animator_path.empty()) {
            if (MP_UserInstanceProperties* p1 = localPlayerProps(1)) {
                float introTime = 0.0f;
                if (p1->socket_number >= 0 &&
                        g_autoplay->activeOrFinishedTimeWithPrefix(
                            GlobalSteam.intro_animator_path, "global intro socket ", introTime)) {
                    static CameraNode drcIntroCam;
                    drcIntroCam.parent = cinematic->parent;
                    drcIntroCam.setLocalPosition(cinematic->getLocalPosition());
                    drcIntroCam.setLocalRotationQuaternion(cinematic->getLocalRotationQuaternion());
                    drcIntroCam.setLocalScale(cinematic->getLocalScale());
                    drcIntroCam.fov = cinematic->fov;
                    drcIntroCam.h_offset = cinematic->h_offset;
                    drcIntroCam.v_offset = cinematic->v_offset;
                    if (auto* camNode = dynamic_cast<CameraNode*>(cinematic)) {
                        drcIntroCam.nearClip = camNode->nearClip;
                        drcIntroCam.farClip = camNode->farClip;
                        drcIntroCam.cullMask = camNode->cullMask;
                    }
                    const std::string clipName = "global intro socket " + std::to_string(p1->socket_number);
                    if (g_autoplay->sampleAnimationToNode(GlobalSteam.intro_animator_path, clipName, introTime, drcIntroCam)) {
                        return &drcIntroCam;
                    }
                }
            }
        }
        return cinematic;
    }
    if (MP_UserInstanceProperties* props = localPlayerProps(screenIdx)) {
        if (props->cam && props->cam->cam) return props->cam->cam;
        if (props->state_manager && props->state_manager->cam) return props->state_manager->cam;
    }
    return nullptr;
}

inline void buildCameraMatrices(Node* camNode, float aspect, Mat4& outView, Mat4& outProj) {
    if (!camNode) return;
    const Mat4 world = cameraWorldTransform(*camNode);
    outView = mat4_affineInverse(world);
    const float fovDeg = (camNode->fov > 1.0f && camNode->fov < 175.0f) ? camNode->fov : 57.5f;
    const float fovy = fovDeg * (3.14159265358979323846f / 180.0f);
    outProj = mat4_perspective(fovy, aspect, 0.05f, 4000.0f);
}

inline bool isPlayerCursorVisible(int screenIdx) {
    if (MP_UserInstanceProperties* props = localPlayerProps(screenIdx)) {
        if (!props->cursor) return false;
        if (props->cursor->cursor_visible || props->cursor->checking_options) {
            return true;
        }
        if (GlobalSteam.pause_owner_screen == screenIdx
                && props->intermediary && props->intermediary->ingame_lobby_ui
                && props->intermediary->ingame_lobby_ui->viewing_ui) {
            return true;
        }
    }
    return false;
}

inline void syncOfflineLobbyFromAccounts() {
    auto& acc = WiiUAccountManager::get();
    const int p0Id = acc.mpPlayerUserId(0);
    const int p1Id = acc.mpPlayerUserId(1);
    const std::string p0Name = acc.mpPlayerDisplayName(0);
    const std::string p1Name = acc.mpPlayerDisplayName(1);
    GlobalSteam.configureOfflineLocalLobby(p0Id, p0Name, p1Id, p1Name);
    GlobalVariables.mp_debugging = false;
    GlobalVariables.steam_id_version_checked_array.clear();
    GlobalVariables.steam_id_version_checked_array.push_back(p0Id);
    GlobalVariables.steam_id_version_checked_array.push_back(p1Id);
}

inline std::string profileConfigPath() {
    return "/vol/external01/save/openbr/profile.cfg";
}

} // namespace mp_runtime
