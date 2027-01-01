#pragma once
#include "RuntimeAppearanceApi.h"
#include "RuntimeResourceApi.h"
#include <type_traits>
#include <limits>

namespace GRuntime {
inline bool SameMaterialValue(const MaterialValue& a, const MaterialValue& b) {
    if (a.index() != b.index()) return false;
    return std::visit([&](const auto& left) {
        using T = std::decay_t<decltype(left)>;
        const auto& right = std::get<T>(b);
        if constexpr (std::is_same_v<T,Color>) return left.R==right.R && left.G==right.G && left.B==right.B && left.A==right.A;
        else if constexpr (std::is_same_v<T,Vector2>) return left.X==right.X && left.Y==right.Y;
        else if constexpr (std::is_same_v<T,Vector3>) return left.X==right.X && left.Y==right.Y && left.Z==right.Z;
        else if constexpr (std::is_same_v<T,Vector4>) return left.X==right.X && left.Y==right.Y && left.Z==right.Z && left.W==right.W;
        else return left==right;
    },a);
}
inline bool IsValidMaterialValue(const MaterialValue& value) {
    return std::visit([](const auto& field) {
        using T = std::decay_t<decltype(field)>;
        if constexpr (std::is_same_v<T,ResourceReference>) return !field.Guid.empty() && field.Guid.find('\0')==std::string::npos;
        else if constexpr (std::is_same_v<T,Color>) return std::isfinite(field.R) && std::isfinite(field.G) &&
            std::isfinite(field.B) && field.A>=0 && field.A<=1;
        else if constexpr (std::is_same_v<T,Vector2>) return std::isfinite(field.X) && std::isfinite(field.Y);
        else if constexpr (std::is_same_v<T,Vector3>) return std::isfinite(field.X) && std::isfinite(field.Y) && std::isfinite(field.Z);
        else if constexpr (std::is_same_v<T,Vector4>) return std::isfinite(field.X) && std::isfinite(field.Y) &&
            std::isfinite(field.Z) && std::isfinite(field.W);
        else return std::isfinite(field);
    },value);
}

namespace MaterialOverrides {
inline bool Assign(MaterialRenderData& m, const MaterialOverride& entry) {
    const auto& name = entry.Name;
    const auto& value = entry.Value;
    if (name.empty() || name.find('\0')!=std::string::npos || !IsValidMaterialValue(value)) return false;
    if (!m.Shader.Guid.empty()) {
        // Only prepared material properties are writable. Frame, Draw, light
        // tables and pipeline state are never exposed in these two arrays.
        if (const auto* texture = std::get_if<ResourceReference>(&value)) {
            for (auto& t : m.Textures) if (t.Name==name) { t.Texture=*texture; return true; }
            return false;
        }
        for (auto& p : m.Properties) if (p.Name==name) {
            if (p.IsColor!=std::holds_alternative<Color>(value)) return false;
            switch (p.Type) {
            case ShaderValueType::Float:
                if (const auto* v=std::get_if<float>(&value)) { p.Numbers[0]=*v; return true; }
                break;
            case ShaderValueType::Int:
                if (const auto* v=std::get_if<std::int32_t>(&value)) { p.Integer=*v; return true; }
                break;
            case ShaderValueType::UInt:
                if (const auto* v=std::get_if<std::uint32_t>(&value)) { p.Unsigned=*v; return true; }
                break;
            case ShaderValueType::Float2:
                if (const auto* v=std::get_if<Vector2>(&value)) { p.Numbers[0]=v->X; p.Numbers[1]=v->Y; return true; }
                break;
            case ShaderValueType::Float3:
                if (const auto* v=std::get_if<Vector3>(&value)) {
                    p.Numbers[0]=v->X; p.Numbers[1]=v->Y; p.Numbers[2]=v->Z; return true;
                }
                break;
            case ShaderValueType::Float4:
                if (const auto* v=std::get_if<Vector4>(&value)) {
                    p.Numbers[0]=v->X; p.Numbers[1]=v->Y; p.Numbers[2]=v->Z; p.Numbers[3]=v->W; return true;
                }
                if (const auto* v=std::get_if<Color>(&value)) {
                    p.Numbers[0]=v->R; p.Numbers[1]=v->G; p.Numbers[2]=v->B; p.Numbers[3]=v->A; return true;
                }
                break;
            }
            return false;
        }
        return false;
    }
    const bool lit = m.ShadingModel==MaterialShadingModel::Lit;
    const auto set = [&](auto& dst) {
        if (const auto* v=std::get_if<std::decay_t<decltype(dst)>>(&value)) { dst=*v; return true; }
        return false;
    };
    const auto range = [&](float& dst, float high=1.0f) {
        const auto* v=std::get_if<float>(&value);
        if (!v || *v<0 || *v>high) return false;
        dst=*v;
        return true;
    };
    if (name=="BaseColor") return set(m.BaseColor);
    if (name=="BaseColorTexture") return set(m.BaseColorTexture);
    if (name=="BaseColorTextureST") return set(m.BaseColorTextureST);
    if (name=="Metallic") return range(m.Metallic);
    if (name=="Roughness") return range(m.Roughness);
    if (!lit) return false;
    if (name=="Emission") return set(m.EmissionColor);
    if (name=="NormalTexture") return set(m.NormalTexture);
    if (name=="NormalTextureST") return set(m.NormalTextureST);
    if (name=="NormalScale") return range(m.NormalScale,std::numeric_limits<float>::max());
    if (name=="AlphaCutoff") return m.AlphaClip && range(m.AlphaCutoff);
    if (name=="Stylization") return range(m.Stylization);
    if (name=="ShadowTint") return set(m.StylizedShadowTint);
    if (name=="LightThreshold") return range(m.LightThreshold);
    if (name=="LightSoftness") return range(m.LightSoftness);
    if (name=="ColorSaturation") return range(m.ColorSaturation,2.0f);
    return false;
}
}

// Apply a validated snapshot to a private copy of the material template.
// Discard that copy on failure (e.g. after a layout changed during reimport).
inline bool ApplyMaterialValues(MaterialRenderData& material, std::uint32_t slot,
                                std::span<const MaterialOverride> overrides, std::string& error) {
    error.clear();
    for (const auto& entry : overrides) {
        if (entry.Slot==slot && !MaterialOverrides::Assign(material,entry)) {
            error="Invalid material property at slot "+std::to_string(slot)+": "+entry.Name;
            return false;
        }
    }
    return true;
}
}
