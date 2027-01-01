#include "MeshRendererComponent.h"
#include "RendererAppearance.h"
#include "ComponentFactory.h"
#include "../../Tools/FrameTiming.h"
#include <utility>

namespace GRuntime {
MeshRendererComponent::MeshRendererComponent(IGameObject* owner)
    : BuiltinComponent<IMeshRendererComponent>(owner, "GRuntime.MeshRenderer") {}
MeshRendererComponent::~MeshRendererComponent() = default;
ResourceReference MeshRendererComponent::GetMaterial(std::size_t slot) const {
    return slot < _Materials.size() ? _Materials[slot] : ResourceReference{};
}
bool MeshRendererComponent::SetMaterial(std::size_t slot, const ResourceReference& material) {
    // 允许替换已有槽位或在末尾追加，不接受造成巨大稀疏数组的下标。
    if (slot > _Materials.size() || slot >= 1024) return false;
    if (slot < _Materials.size() && _Materials[slot] == material) return true;
    try {
        if (slot == _Materials.size()) _Materials.push_back(material);
        else {
            ResourceReference replacement = material;
            std::swap(_Materials[slot], replacement);
        }
    } catch (...) { return false; }
    MaterialBindingChanged(slot);
    NotifyComponentChanged(_GameObject,this,true);
    return true;
}
bool MeshRendererComponent::SetMaterials(const std::vector<ResourceReference>& materials) {
    if (materials.size() > 1024) return false;
    if (_Materials == materials) return true;
    try {
        std::vector<ResourceReference> replacement = materials;
        _Materials.swap(replacement);
        if (_Appearance) for (std::size_t i=0;i<replacement.size();++i)
            if (i>=_Materials.size() || replacement[i]!=_Materials[i]) MaterialBindingChanged(i);
    } catch (...) { return false; }
    NotifyComponentChanged(_GameObject,this,true);
    return true;
}
void MeshRendererComponent::SetVisible(bool value) {
    if (value == _Visible) return;
    GAMESPROUT_FRAME_COUNT(Runtime,"render/visible_changed",1);
    _Visible = value;
    NotifyComponentChanged(_GameObject, this);
}
bool MeshRendererComponent::SetShadowCastingMode(ShadowCastingMode mode) {
    if(!IsValidShadowCastingMode(mode))return false;
    if(mode==_ShadowCastingMode)return true;
    _ShadowCastingMode=mode;
    NotifyComponentChanged(_GameObject,this);
    return true;
}
void MeshRendererComponent::SetReceiveShadows(bool enabled) {
    if(enabled==_ReceiveShadows)return;
    _ReceiveShadows=enabled;
    NotifyComponentChanged(_GameObject,this);
}
}
