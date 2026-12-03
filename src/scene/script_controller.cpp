#include "generated/controller_manager.h"
#include "generated/button_class.h"
#include "generated/cursor_manager.h"
#include "generated/mouse_raycast.h"
#include "core/godot_compat.h"

void ControllerManager::init() {
    focus_runtime::changed.connect([this] { _on_focus_changed(focus_runtime::get()); });
}
void ControllerManager::update(float) {
    if (OpenBRGlobal.pointer_controls) {
        controller_currently_enabled = false;
        if (cursor && cursor->controller_active) SetMainControllerState(false);
        if (mouseRaycast && mouseRaycast->controller_overriding) mouseRaycast->StopRaycastOverride();
    }
    if (settingVisibility) SetVisibility();
}
void ControllerManager::_on_focus_changed(Node* control) { if (control) previousFocus = control; }
void ControllerManager::SetMainControllerState(bool active) {
    if (OpenBRGlobal.pointer_controls) active=false;
    controller_currently_enabled = active;
    if (!cursor) return;
    cursor->controller_active = active;
    SetPrevFocus(active);
    cursor->SetCursor(cursor->cursor_visible, false);
}
void ControllerManager::onInput(InputEvent* event) {
    if (OpenBRGlobal.pointer_controls) {
        if(cursor && cursor->controller_active) SetMainControllerState(false);
        return;
    }
    if (!event || !cursor || !dynamicallySwappingDevice || !checkingForInput) return;
    if (event->kind == InputEvent::KIND_KEY && static_cast<bool>(IsEventAssignedToNavigation(static_cast<InputEventKey*>(event)))) {
        cursor->controller_active = true; SetPrevFocus(true);
        cursor->SetCursor(cursor->cursor_visible, false);
    } else if (event->kind == InputEvent::KIND_MOUSE_MOTION || event->kind == InputEvent::KIND_MOUSE_BUTTON) {
        cursor->controller_active = false; SetPrevFocus(false);
        cursor->SetCursor(cursor->cursor_visible, false);
    }
}
Variant ControllerManager::IsEventAssignedToNavigation(InputEventKey* key) {
    if (key) for (const auto& action : navigationBinds) if (key->is_action(action)) return true;
    return false;
}
void ControllerManager::SetRebindFocus(bool restore) {
    if (!previousFocus || !cursor) return;
    if (!restore) previousFocus->release_focus();
    else if (cursor->controller_active) previousFocus->grab_focus();
}
void ControllerManager::SetPrevFocus(bool grabbing) {
    if (OpenBRGlobal.pointer_controls) grabbing = false;
    if (grabbing && !fs1) {
        ExitButtons();
        if (settingFilter) for (auto* button : buttons) if (button) button->SetFilter("ignore");
        if (previousFocus) previousFocus->grab_focus();
        fs2 = false; fs1 = true;
    } else if (!grabbing && !fs2) {
        ExitButtons();
        if (previousFocus) previousFocus->release_focus();
        if (stoppingOverride && mouseRaycast) mouseRaycast->StopRaycastOverride();
        if (settingFilter) for (auto* button : buttons) if (button) button->SetFilter("stop");
        fs1 = false; fs2 = true;
    }
}
void ControllerManager::SetVisibility() {
    if (!cursor) return;
    for (auto* node : brackets) if (node) node->setVisible(!OpenBRGlobal.pointer_controls && cursor->controller_active);
    for (auto* node : brackets_3d) if (node) node->setVisible(!OpenBRGlobal.pointer_controls && cursor->controller_active);
}
void ControllerManager::ExitButtons() {
    if (exitingButtons) for (auto* button : buttons) if (button && !button->resetting) button->OnExit();
}

#include "generated/main.h"
#include "generated/mesh_instance_3d_match_fixing.h"
#include "generated/ending_manager.h"
#include "core/co_task.h"

namespace {
co::CheckedTask checkMatchFixing(bool closing) {
    auto* scene = OpenBRGlobal.main;
    if(!scene || !scene->animator_intro || !scene->match_fixing) co_return;
    runtime_owner::Guard owner(scene->lifetime);
    const std::string animation="camera check match fixing";
    if(closing) {
        scene->animator_intro->play_backwards(animation);
        scene->match_fixing->control->hide();
    } else {
        if(scene->match_fixing->focused) co_return;
        scene->animator_intro->play(animation);
    }
    if(!(co_await co::waitSignal(scene->animator_intro->finishedSignal()))) co_return;
    if(closing) {
        if(g_autoplay && g_autoplay->assignedAnimation(scene->animator_intro->path)==animation)
            scene->animator_intro->play("camera idle bathroom");
        scene->match_fixing->focused=false;
    } else scene->match_fixing->control->show();
}
}
void installGlobalScriptBridge() {
    OpenBRGlobal.actionHandler=[](const std::string& action) {
        if(action=="exit_game") { SceneChanger.change("res://scenes/menu.tscn"); return; }
        if(action=="match_fixing_close") { co::detach(checkMatchFixing(true)); return; }
        for(const std::string name:{"env_filter","low_perf_mode","very_low_perf_mode"}) {
            if(action==name+"_on") OpenBRConfig.put("visual",name,true);
            if(action==name+"_off") OpenBRConfig.put("visual",name,false);
        }
    };
    OpenBRGlobal.interactionHandler=[](const std::string& alias) {
        WHBLogPrintf("[Input] source interaction: %s",alias.c_str());
        if(OpenBRGlobal.is_multiplayer) return;
        if(alias=="ending_finish") {
            auto* ending=static_cast<EndingManager*>(OpenBRGlobal.ending_manager);
            if(ending && ending->waitingForInput) { runtime_owner::Guard owner(ending->lifetime); co::detach(ending->ExitGame()); ending->waitingForInput=false; }
            return;
        }
        auto* scene=OpenBRGlobal.main;
        if(!scene) return;
        scene->interact_with(alias);
        if(alias=="bathroom door") scene->load_gambling();
        if(alias=="camera check match fixing") co::detach(checkMatchFixing(false));
        if(alias=="pill choice yes") {
            runtime_owner::Guard owner(scene->lifetime);
            if(g_timers) g_timers->createOneShot(2.4f,[scene] { scene->omni_light_3d_bathroom->hide(); scene->omni_light_3d_bathroom->show(); });
        }
    };
}

// Keep OpenBRGlobal and RenderingServer on the same authored renderer branch.
bool OpenBRGlobalData::is_mobile_renderer() const {
    return ProjectSettings::get_setting("rendering/renderer/rendering_method", "gl_compatibility").asString()=="mobile";
}
