#pragma once
#include "RuntimePhysicsData.h"
#include "GRuntimeApi.h"
#include "RuntimeAnimationData.h"
#include "RuntimeMorphData.h"
#include "RuntimeIndirectLightingData.h"
#include "RuntimeShaderData.h"
#include "Memory/ByteBuffer.h"
#include <array>
#include <memory>
#include <span>
#include <vector>

namespace GRuntime {

struct MeshSection {
    std::uint32_t FirstIndex = 0;
    std::uint32_t IndexCount = 0;
    std::uint32_t MaterialSlot = 0;
};

// 已预处理的顶点与 UInt32 索引原始字节，直接上传 GRHI Buffer。
// 顶点属性均为 float32：Position/Normal 三分量、Color 四分量、UV 两分量。
struct MeshRenderData {
    std::vector<std::uint8_t> Bytes;
    std::uint32_t VertexCount = 0;
    std::uint32_t VertexStride = 0;
    std::uint32_t IndexCount = 0;
    std::uint64_t IndexOffset = 0;
    std::uint32_t PositionOffset = 0;
    std::uint32_t NormalOffset = 12;
    std::int32_t ColorOffset = -1;
    std::int32_t UVOffset = -1;
    std::int32_t BoneIndicesOffset = -1;
    std::int32_t BoneWeightsOffset = -1;
    std::vector<SkinBinding> Bones;
    std::vector<MeshSection> Sections;
    Bounds LocalBounds;
    // Optional static terrain surface, owned by this mesh. Empty preserves the
    // renderer's material slots and vertex colours. Entry 0 overrides the base
    // material (empty uses the section's slot). Entries 1..4 use the float4
    // ColorOffset channels as linear weights, never as a tint. The remaining
    // weight and unbound or unavailable targets belong to the base surface.
    // Targets use built-in Preview or Lit materials. A base alone needs no colour.
    std::vector<ResourceReference> TerrainMaterials;
    // Optional float4 tangent (XYZ and orientation). Channels only contain
    // immutable authored data. Per-instance weights belong to the renderer.
    std::int32_t TangentOffset = -1;
    std::vector<MorphChannel> MorphChannels;
};

inline bool IsValidTerrainMaterialWeights(const std::array<float,4>& weights,std::size_t targetCount) {
    if(targetCount>weights.size())return false;
    float sum=0;
    for(std::size_t channel=0;channel<weights.size();++channel) {
        const float weight=weights[channel];
        if(!(weight>=0 && weight<=1) || (channel>=targetCount && weight!=0))return false;
        sum+=weight;
    }
    return sum<=1.000001f; // Allow roundoff when normalized weights are stored as floats.
}

// Borrowed prepared vertex and UInt32 index bytes. Only positions and indices
// are read when building an optional native collision artifact.
struct MeshCollisionBakeInput {
    std::span<const std::uint8_t> Bytes;
    std::uint32_t VertexCount = 0;
    std::uint32_t VertexStride = 0;
    std::uint32_t IndexCount = 0;
    std::uint32_t PositionOffset = 0;
    std::uint64_t IndexOffset = 0;
};
struct CookedMeshCollisionData {
    std::vector<std::uint8_t> Triangle, Convex;
};

enum class TextureFilter : std::uint8_t { Nearest, Linear };
enum class TextureAddressMode : std::uint8_t { Repeat, ClampToEdge, MirroredRepeat };
struct SamplerSettings {
    TextureFilter MinFilter = TextureFilter::Linear, MagFilter = TextureFilter::Linear;
    TextureAddressMode AddressU = TextureAddressMode::ClampToEdge, AddressV = TextureAddressMode::ClampToEdge;
    TextureFilter MipFilter = TextureFilter::Nearest;
    float MaxAnisotropy = 1;
};
enum class TexturePixelFormat : std::uint8_t { RGBA8, RGBA16Float };
enum class TextureDimension : std::uint8_t { Texture2D, Cube };
// Each cube level contains +X, -X, +Y, -Y, +Z, -Z, in that order.
struct TextureSubresource {
    std::uint32_t MipLevel = 0, ArrayLayer = 0;
    std::uint32_t Width = 0, Height = 0;
    std::uint32_t RowPitch = 0;
    std::uint64_t Offset = 0;
};
struct TextureRenderData {
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    bool SRGB = true;
    // Subresources address this byte buffer. An empty list means one packed
    // 2D level supplied directly by a runtime provider.
    ByteBuffer Pixels;
    SamplerSettings Sampler;
    TexturePixelFormat Format = TexturePixelFormat::RGBA8;
    TextureDimension Dimension = TextureDimension::Texture2D;
    std::uint32_t MipLevels = 1;
    std::vector<TextureSubresource> Subresources;
};

// Immutable prepared texture descriptor. The provider resolves it on its owning
// thread and the Runtime may read the named file on a worker.
struct TexturePrefetchSource {
    std::string ArtifactPath;
    std::uint64_t ArtifactSize = 0;
    std::uint32_t Width = 0, Height = 0;
    bool SRGB = true;
    SamplerSettings Sampler;
    TexturePixelFormat Format = TexturePixelFormat::RGBA8;
    TextureDimension Dimension = TextureDimension::Texture2D;
    std::uint32_t MipLevels = 1;
    std::vector<TextureSubresource> Subresources;
};

// Exactly one source: an absolute UTF-8 path or immutable bytes for the entire
// prepared artifact. ArtifactSize includes all declared mip levels and layers.
struct TextureUploadSource : TexturePrefetchSource {
    // The provider must not mutate these bytes while a lease is outstanding.
    // Runtime uploads from the lease directly, without opening any file.
    std::shared_ptr<const std::vector<std::uint8_t>> ArtifactBytes{};
};

// Optional extension discovered by dynamic_cast from IRuntimeResourceProvider.
// On the provider's owning thread, Runtime queries this extension instead of
// ResolveTexturePrefetch when available. Return false to use LoadTexture.
// Synchronous fallback must use the same authoritative source for this revision.
class GRUNTIME_PUBLIC_TYPE ITextureUploadSourceProvider {
public:
    virtual ~ITextureUploadSourceProvider()=default;
    virtual bool ResolveTextureUploadSource(const ResourceReference& reference,TextureUploadSource& source)=0;
};

struct EnvironmentRenderData {
    TextureRenderData Sky;
    TextureRenderData Specular;
    // Radiance convolved with cosine and divided by pi. Polynomial basis:
    // 1, y, z, x, xy, yz, 3zz-1, xz, xx-yy in cubemap coordinates.
    std::array<Vector3,9> DiffuseSH{};
};
struct FontGlyph {
    std::uint32_t Codepoint = 0;
    std::uint32_t X = 0, Y = 0, Width = 0, Height = 0; // Atlas pixels, top-left origin.
    float BearingX = 0, BearingY = 0; // Offset from baseline to bitmap top-left; Y is down.
    float AdvanceX = 0;
};
struct FontRenderData {
    ResourceReference Atlas;
    float PixelSize = 0, Ascent = 0, Descent = 0;
    std::vector<FontGlyph> Glyphs;
};

enum class MaterialShadingModel : std::uint8_t { Preview, Lit };
struct MaterialRenderData {
    Color BaseColor;
    ResourceReference BaseColorTexture;
    Vector4 BaseColorTextureST{1,1,0,0}; // XY 为平铺倍率，ZW 为 UV 偏移。
    bool DoubleSided = false;
    // Permission for Runtime's automatic grouping, never a requirement to use
    // an instanced shader. Unsupported meshes/passes keep their normal draws.
    bool EnableGPUInstancing = true;
    // Applied within the opaque/transparent category; higher values draw later.
    std::int32_t SortingPriority = 0; // [-50,50].
    MaterialShadingModel ShadingModel = MaterialShadingModel::Preview;
    // Built-in Lit uses linear RGB/HDR colors, as defined by Color. Roughness
    // is perceptual roughness [0,1]; Metallic is [0,1]. Normal maps are linear
    // tangent-space RGB with +Y convention and use their own UV transform.
    float Metallic = 0;
    float Roughness = 0.5f;
    bool SpecularHighlights = true; // Built-in Lit's direct-light specular term.
    bool EnvironmentReflections = true; // Built-in Lit's prefiltered environment specular term.
    bool PlanarReflection = false; // Opt in a horizontal surface to the scene's planar pass.
    ResourceReference NormalTexture;
    Vector4 NormalTextureST{1,1,0,0};
    float NormalScale = 1;
    Color EmissionColor{0,0,0,1};
    // Optional environment-art shading. Zero keeps the existing Lit result;
    // authoring controls never change instancing, geometry or shadow casting.
    float Stylization = 0;
    Color StylizedShadowTint{.65f,.75f,1,1};
    float LightThreshold = .35f, LightSoftness = .25f;
    float ColorSaturation = 1;
    // Empty Shader selects the engine's existing built-in preview material.
    ResourceReference Shader;
    std::vector<MaterialPropertyData> Properties;
    std::vector<MaterialTextureData> Textures;
    // Built-in Lit. Test the product of albedo texture, tint and vertex alpha.
    bool AlphaClip = false;
    float AlphaCutoff = .5f;
    // Only for authored multidirectional cards with per-face normals.
    bool Billboard = false;
};

class IRuntimeResourceProvider {
public:
    virtual ~IRuntimeResourceProvider() = default;
    // Provider 的变化序号；用于判断是否需要核对已缓存资源，不表示全部资源失效。
    virtual std::uint64_t GetRevision() const = 0;
    // 同一 Guid + LocalID 的有效数据或加载依赖变化时递增；Missing 的删除/恢复也须可区分。
    // 精确版本 Provider 的已登记资源查询只读内存。仅提供整体版本的 Provider 可沿用默认粒度。
    virtual std::uint64_t GetResourceRevision(const ResourceReference&) const { return GetRevision(); }
    // 同步读取已预处理数据；失败清空输出并给出原因。不得返回源 FBX/PNG。
    virtual bool LoadMesh(const ResourceReference& reference, MeshRenderData& data, std::string& error) = 0;
    virtual bool LoadTexture(const ResourceReference& reference, TextureRenderData& data, std::string& error) = 0;
    virtual bool LoadMaterial(const ResourceReference& reference, MaterialRenderData& data, std::string& error) = 0;
    virtual bool LoadShader(const ResourceReference&,ShaderRenderData& data,std::string& error) {
        data={};error="Shader loading is unavailable";return false;
    }
    virtual bool LoadPhysicsMaterial(const ResourceReference&,PhysicsMaterialData& data,std::string& error) {
        data={};error="Physics material loading is unavailable";return false;
    }
    virtual bool LoadModel(const ResourceReference&, ModelData& data, std::string& error) { data={};error="Model loading is unavailable";return false; }
    virtual bool LoadPrefab(const ResourceReference&, PrefabData& data, std::string& error) { data={};error="Prefab loading is unavailable";return false; }
    virtual bool LoadSkeleton(const ResourceReference&, SkeletonData& data, std::string& error) { data={};error="Skeleton loading is unavailable";return false; }
    virtual bool LoadAnimationClip(const ResourceReference&, AnimationClipData& data, std::string& error) { data={};error="AnimationClip loading is unavailable";return false; }
    virtual bool LoadAnimatorController(const ResourceReference&, AnimatorControllerData& data, std::string& error) { data={};error="AnimatorController loading is unavailable";return false; }
    virtual bool LoadHumanoidAvatar(const ResourceReference&, HumanoidAvatarData& data, std::string& error) {
        data={};error="Humanoid Avatar provider is unavailable";return false;
    }
    virtual bool LoadAvatarMask(const ResourceReference&, AvatarMaskData& data, std::string& error) { data={};error="AvatarMask loading is unavailable";return false; }
    // Prepared glyph metrics and texture identity. LoadTexture loads the atlas.
    virtual bool LoadFont(const ResourceReference&, FontRenderData& data, std::string& error) {
        data={};error="Font loading is unavailable";return false;
    }
    // Success with empty bytes means this mesh has no native collision artifact
    // for the requested shape type. Runtime can still build from LoadMesh.
    virtual bool LoadMeshCollision(const ResourceReference&, bool convex,
                                   std::vector<std::uint8_t>& bytes, std::string& error) {
        bytes.clear();error.clear();return true;
    }
    // Optional: return an absolute UTF-8 path to immutable prepared texture
    // data. Returning false retains LoadTexture().
    virtual bool ResolveTexturePrefetch(const ResourceReference&, TexturePrefetchSource& source) {
        source={};return false;
    }
    virtual bool LoadEnvironment(const ResourceReference&,EnvironmentRenderData& data,std::string& error) {
        data={};error="Environment loading is unavailable";return false;
    }
    virtual bool LoadIndirectLighting(const ResourceReference&,IndirectLightingRenderData& data,std::string& error) {
        data={};error="Baked indirect lighting is unavailable";return false;
    }
    // Type resolves Source and Parts. Cell additionally resolves the prototype
    // and owns its instance array. No returned value borrows provider memory.
    virtual bool LoadVegetationType(const ResourceReference&,TerrainVegetationData& data,std::string& error) {
        data={};error="Vegetation type loading is unavailable";return false;
    }
    virtual bool LoadVegetationCell(const ResourceReference&,TerrainVegetationData& data,std::string& error) {
        data={};error="Vegetation cell loading is unavailable";return false;
    }
    // Owner-thread, synchronous lookup in the provider's prepared index.
    // Case-sensitive, Assets-relative, e.g. Prefabs/Character.prefab. No I/O.
    // Invalid, absent or ambiguous keys must clear out and report the cause.
    virtual bool ResolvePrefabPath(const std::string& path,ResourceReference& out,std::string& error) const {
        out={};
        error=IsValidPrefabPath(path)?"Prefab path lookup is unavailable":"Invalid Assets-relative Prefab path";
        return false;
    }
    // In-memory index only. False also covers providers unable to confirm absence.
    virtual bool IsMissing(const ResourceReference&) {return false;}
};

}
#include "RuntimeVegetationStream.h"
