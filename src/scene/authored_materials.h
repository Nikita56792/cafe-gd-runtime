#pragma once
#include "node.h"
#include "../content/layout_loader.h"

// Scenes without translated managers still need their authored material links.
// In particular the menu's untextured void cylinder must retain its black tint.
inline void bindStaticAuthoredMaterials(Node& root,const content::SceneLayout& layout) {
    for(const auto& link:layout.materialLinks) {
        Node* node=root.getNode(link.path);
        if(!node) continue;
        for(const auto& source:layout.materials) if(source.id==link.material) {
            StandardMaterial3D& material=node->defaultMaterial;
            material=StandardMaterial3D{};
            material.albedo_color=source.albedo; material.emission=source.emission;
            material.emission_enabled=source.emissionEnabled; material.emission_energy=source.energy;
            material.metallic=source.metallic; material.roughness=source.roughness;
            material.depth_draw_mode=source.depthDrawMode;
            material.transparency=source.transparency; material.texturePath=source.texture;
            node->material_override=link.overrideAll ? &node->defaultMaterial : nullptr;
            node->authoredMaterial=&node->defaultMaterial;
            break;
        }
    }
}
