#pragma once

#include "ResourceReference.h"
#include <cstdint>
#include <string>
#include <vector>

namespace GRuntime {

// Prepared, platform-neutral descriptions. Runtime never compiles source HLSL.
// Pass 0 is ForwardPlus. Opaque depth writers require DepthTest, LessEqual
// and a matching DepthOnly pass at index 1. Both share the base and skinned
// vertex programs, float P/N/C/UV at 0/1/2/3 and identical coverage.
enum class ShaderProgramStage : std::uint8_t { Vertex, Fragment };
enum class ShaderProgramFormat : std::uint8_t { SPIRV, MSL, DXIL, Metallib };
enum class ShaderProgramPlatform : std::uint8_t { Vulkan, Direct3D12, Apple, MacOS, IOS, IOSSimulator };
enum class ShaderValueType : std::uint8_t { Float, Int, UInt, Float2, Float3, Float4 };
enum class ShaderTextureDimension : std::uint8_t { Texture2D };
enum class ShaderUniformSource : std::uint8_t { Draw, Material, Frame, Cluster, SpotShadow };
enum class ShaderCullMode : std::uint8_t { Off, Front, Back };
enum class ShaderBlendMode : std::uint8_t { Opaque, Alpha, PremultipliedAlpha };
// Authored distance comparisons: Less = closer, Greater = farther. Runtime
// converts once when creating the pipeline. Do not invert these in an importer.
enum class ShaderDepthCompare : std::uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };

struct ShaderUniformMember {
    std::string Name;
    ShaderValueType Type=ShaderValueType::Float;
    std::uint32_t Offset=0;
    bool IsColor=false; // Linear color is stored as Float4, distinct from an ordinary vector.
    bool operator==(const ShaderUniformMember&) const = default;
};
struct ShaderUniformBlock {
    std::uint32_t Slot=0,Size=0;
    // Draw is vertex b0/space1: column-major Model, ViewProjection, NormalMatrix,
    // ObjectToClip (offsets 0/64/128/192, total 256 bytes). Use ObjectToClip for
    // local vertex projection (clip Z = W at near, 0 at far). Model and ViewProjection represent absolute world
    // space for shading. Material blocks use reflected members;
    // Size is padded to 16 bytes, retaining the compiler's member offsets.
    // Frame is the named GameSproutFrame block in either stage: Time,
    // CameraPosition, MainLightDirection, MainLightColor (four float4 values,
    // offsets 0/16/32/48, 64 bytes). Engine blocks retain no material Members.
    // Cluster is the final ForwardPlus fragment block, one uint4 of draw
    // flags paired with two view-owned, read-only storage buffers.
    // SpotShadow is optional immediately before Cluster. It owns a 464 B
    // camera + projection block and the sampler after all material textures.
    ShaderUniformSource Source=ShaderUniformSource::Material;
    std::vector<ShaderUniformMember> Members;
    bool operator==(const ShaderUniformBlock&) const = default;
};
struct ShaderTextureBinding {
    std::string Name; // Matches a Texture material property; null uses white.
    std::uint32_t Slot=0;
    ShaderTextureDimension Dimension=ShaderTextureDimension::Texture2D;
};
struct ShaderProgramCode {
    ShaderProgramFormat Format=ShaderProgramFormat::SPIRV;
    ShaderProgramPlatform Platform=ShaderProgramPlatform::Vulkan;
    std::string EntryPoint;
    std::vector<std::uint8_t> Bytes; // MSL includes its terminating NUL.
    bool operator==(const ShaderProgramCode&) const = default;
};
struct ShaderProgramData {
    ShaderProgramStage Stage=ShaderProgramStage::Vertex;
    std::vector<ShaderProgramCode> Codes;
    std::vector<ShaderUniformBlock> Uniforms;
    std::vector<ShaderTextureBinding> Textures;
    std::uint32_t StorageBufferCount=0;
    bool UsesTangent=false; // Vertex input 7, local tangent.xyz and orientation.w.
};
struct ShaderPassData {
    std::string Name="ForwardPlus",LightMode="ForwardPlus";
    ShaderProgramData Vertex;
    ShaderProgramData Fragment{ShaderProgramStage::Fragment,{},{},{}};
    ShaderCullMode Cull=ShaderCullMode::Back;
    ShaderBlendMode Blend=ShaderBlendMode::Opaque;
    bool DepthTest=true,DepthWrite=true;
    ShaderDepthCompare DepthCompare=ShaderDepthCompare::LessEqual;
    // A mesh uses Vertex or SkinnedVertex with the same local P/N/T from the
    // base mesh or computed stream. Inputs 4/5/6 are indices/weights/slot.
    // Storage 0/1: palette offsets (uint), bone matrices (three float4 rows).
    // Procedural draws have no skinned entry. Depth and shadow reuse both.
    ShaderProgramData SkinnedVertex;
};
struct ShaderRenderData {
    std::string Name;
    std::vector<ShaderPassData> Passes;
};
struct MaterialPropertyData {
    std::string Name;
    ShaderValueType Type=ShaderValueType::Float;
    // Scalar float/vector values use Numbers; Int and UInt preserve integer bits.
    float Numbers[4]{};
    std::int32_t Integer=0;
    std::uint32_t Unsigned=0;
    bool IsColor=false; // Matches ShaderUniformMember::IsColor for typed instance overrides.
};
struct MaterialTextureData {
    std::string Name;
    ResourceReference Texture;
};

}
