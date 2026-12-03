#pragma once
#include "../generated/m_p__description_manager.h"
#include "../generated/m_p__interaction_manager.h"
#include "../generated/m_p__pickup_indicator.h"
#include "../generated/m_p__user_instance_properties.h"
#include "../generated/m_p__user_camera_look.h"
#include "../generated/m_p__interaction_branch.h"
#include "../core/godot_compat.h"

// The original network client has one local hover/description intermediary.
// Two local viewports must retain independent hover ownership, while the world
// item still has one shared lift animation.
namespace mp_runtime {
inline MP_PickupIndicator* hoveredIndicator(MP_InteractionManager* interaction) {
    if(!interaction || !interaction->properties || !interaction->properties->major_permission_enabled
       || !interaction->properties->is_active
       || (interaction->properties->camera_look && interaction->properties->camera_look->looking_active)
       || !is_instance_valid(interaction->activeParent)) return nullptr;
    for(auto* child:interaction->activeParent->getChildrenArray())
        if(auto* indicator=gd_script_cast<MP_PickupIndicator>(child))
            if(indicator->interactionBranch && indicator->interactionBranch->interactionAllowed
               && !indicator->interactionInvalid) return indicator;
    return nullptr;
}
inline void updateLocalHoverDescription(MP_InteractionManager& interaction) {
    if(!GlobalSteam.local_dual_screen || !interaction.description) return;
    auto* indicator=hoveredIndicator(&interaction);
    Node* target=indicator ? interaction.activeParent : nullptr;
    if(target==interaction.current_hover_parent) return;
    interaction.current_hover_parent=target;
    auto* description=interaction.description;
    if(indicator && description->uiArray.size()>=2) {
        description->uiArray[0]->text=indicator->itemName;
        description->uiArray[1]->text=indicator->itemDescription;
        description->BeginLerp();
    } else {
        description->EndLerp();
        description->started=false;
    }
}
inline bool updateSharedPickupHover(MP_PickupIndicator& indicator) {
    if(!GlobalSteam.local_dual_screen) return false;
    bool hovered=false;
    for(auto* node:GlobalSteam.local_player_props) {
        auto* player=static_cast<MP_UserInstanceProperties*>(node);
        if(player && hoveredIndicator(player->interaction)==&indicator) hovered=true;
    }
    if(hovered && !indicator.fs) {indicator.BeginPickup();indicator.fs=true;indicator.fs2=false;}
    if(!hovered && !indicator.fs2) {indicator.Revert();indicator.fs=false;indicator.fs2=true;}
    return true;
}
inline bool checkLocalDescription(MP_DescriptionManager& description) {
    if(!GlobalSteam.local_dual_screen) return false;
    if(!hoveredIndicator(description.interaction) && description.started) {
        description.EndLerp();description.started=false;
        if(description.interaction) description.interaction->current_hover_parent=nullptr;
    }
    return true;
}
}
