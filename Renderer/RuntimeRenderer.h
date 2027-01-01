#pragma once
#include "Api/RuntimeRenderApi.h"
#include "Api/RuntimeAppearanceApi.h"
#include "Api/RuntimeSurfaceData.h"
#include "Api/RuntimeEnvironmentApi.h"
#include "Api/RuntimeWeatherApi.h"
#include "Api/RuntimeVegetationEffectsApi.h"
#include "Api/RuntimeVegetationStream.h"
#include "RuntimeShaders.h"
#include "RuntimeRenderResourceLease.h"
#include "RuntimeFrustum.h"
#include "RuntimeShadowDepth.h"
#include "RuntimeMeshProjection.h"
#include "RuntimeGpuTiming.h"
#include "RuntimeShaderVertexInput.h"
#include "GRHIApi.h"
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace GRuntime {
class Runtime;
class RenderResourceCache;
class MeshComponent;
class SkinnedMeshRendererComponent;
class Scene;
class GameObjectState;
struct RenderObjectChange;
struct RenderObjectTransform;
struct CachedRenderObjectTransform;
struct TerrainVegetationData;
namespace RuntimeShadowMath { struct CascadeSet; class CasterVisibility; }
namespace RenderEnvironment { struct Uniform; }
class Renderer : public IRuntimeViewport,public IVegetationLODView,public IVegetationEffectsView,
                 public IPresentationControl,public IRuntimeGpuTiming {
public:
    Renderer(Runtime& runtime,GRHI::IDevice& device,IRuntimeResourceProvider& resources);
    static Renderer* CreateWindowRenderer(Runtime&,GRHI::IDevice&,IRuntimeResourceProvider&,GRHI::ISurface*);
    ~Renderer() override;
    Renderer(const Renderer&)=delete;
    Renderer& operator=(const Renderer&)=delete;
    bool Render(const RenderView& view) override;
    bool ReadPixels(std::vector<std::uint8_t>&,std::string&) override;
    bool ReadLinearColorHalf(std::vector<std::uint8_t>&,std::string&) override;
    bool Resize(std::uint32_t,std::uint32_t,std::string&) override;
    bool SupportsPresentationMode(PresentationMode mode) const override;
    PresentationMode GetPresentationMode() const override;
    bool SetPresentationMode(PresentationMode mode,std::string& error) override;
    void SetGpuTimingEnabled(bool enabled) override;
    GpuTimingState PollGpuTiming(GpuFrameTiming& out) override;

    const std::string& GetLastError() const override {return _Error;}
    const RenderStatistics& GetStatistics() const override {return _Statistics;}
    void SetVegetationLODEnabled(bool enabled) override;
    bool SetVegetationEffects(const VegetationEffectsSettings&) override;
    VegetationEffectsSettings GetVegetationEffects() const override {return _VegetationEffects;}
    TerrainVegetationLODStatistics GetVegetationLODStatistics() const override {return _VegetationLODStats;}
    bool GetRenderedCamera(RenderedCamera& camera) const override;
    bool Raycast(IScene* scene,const WorldRay& worldRay,SceneRaycastHit& hit,std::uint32_t cullingMask=~0u) override;
    bool GetWorldBounds(IScene* scene,std::uint64_t objectID,WorldBounds& bounds) override;
    bool AppendSelectionOutline(IScene* scene,std::uint64_t objectID,DebugDrawList& draw,
        const Color& tint,bool depthTest) override;
    bool AppendColliderWireframes(IScene* scene,const ColliderDebugOptions& options,DebugDrawList& draw) override;
protected:
    template<class Timing> bool RenderFrame(const RenderView&,Timing);
private:
    friend class RenderResourceCache;
    GRHI::IPresentationControl* PresentationControl() const;
    struct ResourceKey {
        std::string Guid;std::uint64_t LocalID=0;
        explicit ResourceKey(const ResourceReference& reference):Guid(reference.Guid),LocalID(reference.LocalID) {}
        bool operator<(const ResourceKey& other) const {return std::tie(Guid,LocalID)<std::tie(other.Guid,other.LocalID);}
    };
    struct SurfaceCache;
    struct SurfaceShape;
    struct MorphShape;
    struct MorphSource {
        struct Vertex { Vector3 Position; std::uint32_t First; Vector3 Normal; std::uint32_t Count; Vector4 Tangent; };
        struct Range { Vector3 Minimum{},Maximum{}; };
        struct JointRange { std::uint32_t Target; Range Delta; };
        static_assert(sizeof(Vertex)==48);
        std::vector<Vertex> Base,Deltas;
        std::vector<Range> Ranges;
        std::vector<std::vector<JointRange>> JointRanges;
        struct ExactQuery {
            std::vector<float> Factors;
            std::vector<Mat4> Palette;
            std::vector<Vector3> Positions;
        };
        std::unique_ptr<ExactQuery> LastQuery;
        std::size_t NextSweep=64;
        std::map<std::vector<float>,std::weak_ptr<MorphShape>> Shapes;
        std::unique_ptr<GRHI::IBuffer> Vertices,Targets;
        bool Ready=false,Pending=false;
    };
    struct MeshGPU {
        std::shared_ptr<MorphSource> Morph;
        mutable std::shared_ptr<SurfaceCache> Surface;
        std::uint64_t ResourceRevision=0;
        std::uint64_t SortRank=0;
        std::uint64_t SkinBoundsIdentity=0;
        struct SkinVertex { std::uint32_t Bones[4]{}; float Weights[4]{}; };
        struct SkinInfluenceBounds {
            std::size_t Joint=0;
            double Center[3]{},Extent[3]{},Magnitude[3]{};
        };
        struct SkinVertexStream {
            std::unique_ptr<GRHI::IBuffer> Buffer;
            std::uint32_t Stride=0;
            std::int32_t Color=-1,UV=-1,BoneIndices=-1,BoneWeights=-1;
        };
        MeshRenderData Data;
        std::uint8_t TerrainChannels=0; // Nonzero weight channels in this mesh.
        std::vector<Vector3> Positions;
        // Material-dependent CPU picking attributes are kept only for cutout
        // or multi-view card meshes, and for their generated draw geometry.
        struct PickVertex { Vector3 Normal; Vector2 UV; float Alpha=1; };
        std::vector<PickVertex> PickVertices;
        bool CachePickVertices(const MeshRenderData&);
        std::vector<SkinVertex> Skin;
        std::vector<SkinInfluenceBounds> JointBounds;
        double MinimumSkinWeightSum=1.0,MaximumSkinWeightSum=1.0;
        bool HasCompleteSkinBindings() const {
            return !Data.Bones.empty()&&Data.BoneIndicesOffset>=0&&Data.BoneWeightsOffset>=0&&Skin.size()==Positions.size();
        }
        std::vector<std::uint32_t> Indices;
        GRHI::IBuffer* Buffer=nullptr;
        ~MeshGPU() {delete Buffer;}
        std::array<std::unique_ptr<MeshGPU>,2> VegetationLODs;
        // An empty second entry means both derived meshes were byte-identical.
        MeshGPU* VegetationGeometry(unsigned level) {
            if(!level||!VegetationLODs[0])return this;
            return VegetationLODs[level>1&&VegetationLODs[1]?1:0].get();
        }
        bool VegetationLODChecked=false;
        float CardMode=2; // Side count and angular origin for authored card fans.
        std::unique_ptr<GRHI::IBuffer> SkinColorIndices,SkinOrderedColorIndices,SkinDepthIndices;
        SkinVertexStream PackedSkinVertices;
        bool SkinHasNonWhiteVertexColor=false;
        // A private render-only bound derived from validated vertex positions.
        // Does not replace the provider's authored/queried LocalBounds contract.
        Vector3 CullMinimum,CullMaximum;
        bool CullBoundsKnown=false;
        Vector3 ReferencedMinimum,ReferencedMaximum;
        bool ReferencedBoundsKnown=false;
        std::string Error;
    };
    struct MeshPreviewGPU {
        RenderMeshPreview Source;
        MeshGPU Geometry;
        std::uint64_t LastUsedFrame=0;
    };
    struct TextureGPU {
        std::uint64_t ResourceRevision=0;
        GRHI::ITexture* Texture=nullptr;
        GRHI::ISampler* Sampler=nullptr;
        bool SRGB=false;
        std::string Error;
        struct PickMip {
            std::uint32_t Width=0,Height=0;
            std::vector<std::uint8_t> Alpha;
        };
        std::vector<PickMip> PickMips;
        SamplerSettings PickSampler;
        bool CachePickAlpha(TextureRenderData&);
    };
    struct EnvironmentGPU {
        std::uint64_t ResourceRevision=0;
        std::unique_ptr<GRHI::ITexture> Sky,Specular;
        std::array<Vector3,9> DiffuseSH{};
        float SpecularMaxLOD=0;
        bool SkyAttempted=false;
        std::string Error;
    };
    struct IndirectAtlasGPU {
        struct Region {
            std::array<std::uint32_t,3> Dimensions{};
            std::uint32_t FirstRow=0;
        };
        std::unique_ptr<GRHI::ITexture> Texture;
        std::vector<std::uint64_t> ResourceRevisions;
        std::vector<Region> Regions;
        std::string Error;
        std::uint64_t LastUsed=0;
    };
    struct ColliderMeshWire {
        ResourceReference Reference;
        bool Convex=false;
        Mat4 Relative;
        std::vector<std::pair<Vector3,Vector3>> Edges;
        std::string Error;
    };
    struct BoundUniform {std::uint32_t Slot=0;std::vector<std::uint8_t> Bytes;};
    struct LitSurfaceMaps {
        ResourceReference ORM,Transmission;
        // Only successful linear color bindings. Texture replacement bumps
        // the shared resource generation even if the material did not change.
        std::uint64_t BoundGeneration=0;
        TextureGPU* BoundORM=nullptr;
        TextureGPU* BoundTransmission=nullptr;
        Vector4 ORMTextureST{1,1,0,0},TransmissionTextureST{1,1,0,0};
        Vector4 ORMTextureRemapScale{1,1,1,0},ORMTextureRemapBias{};
        Color TransmissionTint{1,1,1,1};
        float TransmissionStrength=0;
    };
    struct ShaderGPU;
    struct Material {
        std::uint64_t ResourceRevision=0;
        std::uint64_t SortRank=0;
        MaterialRenderData Data;bool Loaded=false;std::string Error;
        const Material* Template=nullptr;
        std::span<const MaterialOverride> Parameters;
        const Material* Root() const {return Template?Template:this;}
        LitSurfaceMaps Surface;
        bool ShaderAttempted=false;
        // Published with the successful binding and cleared before the
        // shared cache releases its program or any dependent texture.
        ShaderGPU* BoundShader=nullptr;
        std::vector<BoundUniform> VertexUniforms,FragmentUniforms,DepthUniforms;
        std::vector<TextureGPU*> ShaderTextures,DepthTextures;
        TextureGPU* BaseColorTexture=nullptr;
        TextureGPU* NormalTexture=nullptr;
        bool BaseColorAttempted=false,NormalAttempted=false;
        bool TexturePrefetchConsidered=false,TexturePredictionDeferred=false;
        std::string BaseColorError,NormalError;
    };
    struct Appearance {
        SurfaceBinding Binding;
        bool BindingFailed=false;
        RendererAppearanceSnapshot Values;
        std::map<std::uint32_t,Material> Materials;
    };
    struct MorphShape {
        std::shared_ptr<SurfaceShape> Surface;
        std::shared_ptr<MorphSource> Source;
        std::vector<float> Factors;
        std::vector<MeshGPU::SkinInfluenceBounds> JointBounds;
        Vector3 CullMinimum{},CullMaximum{};
        double MinimumSkinWeightSum=1,MaximumSkinWeightSum=1;
        std::uint32_t Active=0;
        std::unique_ptr<GRHI::IBuffer> Weights,Output;
        bool Ready=false,Pending=false;
    };
    struct MorphSubmission {
        std::vector<std::shared_ptr<MorphShape>> Pending,Previous;
        std::unordered_set<const MorphShape*> Seen;
        std::unordered_set<const void*> Instances;
        bool Submitted=false;
        ~MorphSubmission();
    };
    struct ShaderGPU {
        std::uint64_t ResourceRevision=0;
        ShaderRenderData Data;
        std::unique_ptr<GRHI::IShader> Vertex,SkinnedVertex,Fragment,DepthFragment;
        bool Loaded=false;
        std::string Error;
    };
    struct ShaderPipelineKey {
        std::string Guid;std::uint64_t LocalID=0;
        GRHI::TextureFormat Format=GRHI::TextureFormat::Unknown;
        bool Negative=false,DepthOnly=false,Overdraw=false;
        ShaderVertexLayout Layout;
        bool operator<(const ShaderPipelineKey& other) const {
            return std::tie(Guid,LocalID,Format,Negative,DepthOnly,Overdraw,Layout)<
                std::tie(other.Guid,other.LocalID,other.Format,other.Negative,other.DepthOnly,other.Overdraw,other.Layout);
        }
    };
    struct PipelineKey {
        GRHI::TextureFormat Format=GRHI::TextureFormat::Unknown;
        std::uint32_t Stride=0,Position=0,Normal=0;
        std::int32_t Color=-1,UV=-1,BoneIndices=-1,BoneWeights=-1;
        GRHI::VertexFormat BoneIndexFormat=GRHI::VertexFormat::UInt32x4;
        bool Grid=false,DoubleSided=false,Negative=false,DebugTriangles=false,DepthTest=true,Lit=false,Instanced=false,Shadow=false;
        bool EnvironmentReflections=false;
        bool SpatialLighting=false;
        bool MappedLit=false;
        bool TerrainOverlay=false;
        bool MaskedShadow=false,Prepass=false,Overdraw=false,Morph=false,Tinted=false;
        std::uint32_t TintSlot() const {return MorphSlot()?3u:2u;}
        std::uint32_t MorphSlot() const {
            const bool extra=BoneIndices>=0||((!Shadow||MaskedShadow)&&(Color>=0||UV>=0));
            return Morph&&extra?(Instanced?2u:1u):0u;
        }
        bool operator<(const PipelineKey& other) const {
            return std::tie(Format,Stride,Position,Normal,Color,UV,BoneIndices,BoneWeights,BoneIndexFormat,Grid,DoubleSided,Negative,DebugTriangles,DepthTest,Lit,Instanced,Shadow,EnvironmentReflections,SpatialLighting,MappedLit,TerrainOverlay,MaskedShadow,Prepass,Overdraw,Morph,Tinted)<
                std::tie(other.Format,other.Stride,other.Position,other.Normal,other.Color,other.UV,other.BoneIndices,other.BoneWeights,other.BoneIndexFormat,other.Grid,other.DoubleSided,other.Negative,other.DebugTriangles,other.DepthTest,other.Lit,other.Instanced,other.Shadow,other.EnvironmentReflections,other.SpatialLighting,other.MappedLit,other.TerrainOverlay,other.MaskedShadow,other.Prepass,other.Overdraw,other.Morph,other.Tinted);
        }
    };
    struct Depth {GRHI::ITexture* Texture=nullptr;std::uint64_t LastUsed=0;};
    struct VegetationCell;
    struct VegetationPart {
        VegetationCell* Cell=nullptr;
        ResourceReference Mesh;
        std::vector<ResourceReference> Materials;
        std::vector<Material*> MaterialCache;
        MeshGPU* Geometry=nullptr;
        Mat4 LocalTransform;
        float MinTransitionLimit=0,MaxTransitionLimit=0;
        float MinDistance=0,MaxDistance=0;
        std::uint64_t ShaderDiagnosticFrame=0;
    };
    struct VegetationCell {
        std::vector<VegetationPart> Parts;
        std::vector<Mat4> LocalTransforms;
        // One local origin per plant with a valid draw.
        std::vector<Vector3> PlantOrigins;
        // Distances, selection and visibility in local traversal order. Only
        // changes are propagated back into the full render object snapshot.
        struct ColorItem {
            std::uint32_t Plant,Part;
            std::uint8_t Level=0,Secondary=0,Fade=0;
            bool Negative=false,Culled=false,Outside=false,Tested=false,Predict=false,ShadowsOnly=false;
        };
        std::vector<WorldPoint> WorldOrigins;
        std::vector<ColorItem> ColorItems;
        std::size_t ColorBase=0;
        std::size_t First=0,OpaqueSlots=0;
        std::uint32_t ResidentFirst=0;
        std::uint64_t CellRevision=0,PrototypeRevision=0;
        ResourceReference CellKey,PrototypeKey;
        // Camera motion within this radius cannot bring any plant back
        // across the last authored distance transition.
        WorldPoint RangeCamera{};
        std::size_t PreparedFirst=static_cast<std::size_t>(-1);
        std::uint32_t PreparedResidentFirst=0;
        float RangeWidth=0;
        bool RangeKnown=false,RangeLODEnabled=false;
        double LastTransition=0,StableRadius=0;
        bool HasSelectedCasters=true;
        // The single-atlas caster list follows cell order. A distance
        // transition affects only the cells containing the changed parts.
        std::size_t CasterSlot=0;
        // A mesh may supply several sections but contributes just one bound.
        std::size_t CasterBoundStart=0,CasterBoundCount=0;
        bool CasterSelectionDirty=true,CasterBillboards=false;
        bool Retained=false;
        float BoundsWindStrength=0,WindPadding=0;
        Mat4d World;
        Vector3 Minimum,Maximum;
        RenderFrustum::Box WorldBox;
        bool ResourcesReady=false,HasBounds=false,Outside=false,SkippedTransforms=false,HasLOD=false,HasRanges=false;
    };
    struct DrawObject {
        std::shared_ptr<Appearance> Look;
        std::shared_ptr<MorphShape> Shape;
        bool MorphResolved=false;
        bool FollowsSurface() const {return Look&&Look->Binding.Data;}
        bool SurfaceFailed() const {return Look&&Look->BindingFailed;}
        Vector3 Minimum(const MeshGPU& mesh) const {return Shape?Shape->CullMinimum:mesh.CullMinimum;}
        Vector3 Maximum(const MeshGPU& mesh) const {return Shape?Shape->CullMaximum:mesh.CullMaximum;}
        std::uint64_t ObjectID=0;
        std::uint32_t InstanceIndex=0;
        // CPU array order is used by visibility, picking and the scene journal.
        // Only the GPU streams and palette offsets use this independent address.
        std::uint32_t MeshSlot=0;
        Mat4d WorldModel;
        Mat4 Model,Normal;
        ResourceReference Mesh;
        std::vector<ResourceReference> Materials;
        // Renderer-owned resource pointers, invalidated with the resource
        // cached resource generation. No Runtime node pointers survive between frames.
        MeshGPU* Geometry=nullptr;
        const MeshRenderData* MeshPreview=nullptr;
        std::vector<Material*> MaterialCache;
        VegetationPart* Vegetation=nullptr;
        std::uint32_t ResidentSlot() const {
            if(!Vegetation)return MeshSlot;
            const auto& cell=*Vegetation->Cell;
            return cell.ResidentFirst+std::uint32_t(InstanceIndex-cell.First);
        }
        std::uint32_t PlantIndex=0,PlantOrdinal=0;
        float WindPadding=0;
        std::uint8_t VegetationLOD=0,VegetationFade=0,SecondaryLOD=0;
        std::uint32_t OpaqueSlots=0;
        bool VegetationRangeCulled=false;
        bool HasSecondaryLOD() const {
            return VegetationFade&&Vegetation&&!Vegetation->Cell->HasRanges&&Geometry&&Geometry->VegetationLODs[0];
        }
        MeshGPU* RenderGeometry(bool secondary=false) const {
            const auto level=secondary?SecondaryLOD:VegetationLOD;
            return Geometry?Geometry->VegetationGeometry(level):nullptr;
        }
        const auto& MaterialBindings() const {return Vegetation?Vegetation->Materials:Materials;}
        const auto& CachedMaterials() const {return Vegetation?Vegetation->MaterialCache:MaterialCache;}
        auto& CachedMaterials() {return Vegetation?Vegetation->MaterialCache:MaterialCache;}
        Material* TerrainBase=nullptr;
        bool BoundsInitialized=false;
        bool CullBoxKnown=false;
        RenderFrustum::Box CullBox;
        std::string Name;
        std::vector<Mat4> SkinMatrices;
        std::size_t SkinStateIndex=0;
        bool Skinned=false;
        bool Inactive=false;
        bool SkinPoseReady=false;
        bool SkinUploadDirty=false;
        bool SkinOutsideFrustum=false;
        bool StaticShadowCaster=false;
        ShadowCastingMode ShadowMode=ShadowCastingMode::On;
        bool ReceiveShadows=true;
        bool Negative=false;
        std::uint8_t Layer=0;
        std::uint64_t ReflectionProbeFrame=0,ReflectionProbeGeneration=0;
        std::size_t ReflectionProbeIndex=0;
    };
    struct SkinnedDrawState {
        std::size_t ObjectIndex;
        Bounds LocalBounds;
        std::uint64_t OverrideRevision=0;
        SkinnedMeshRendererComponent* SnapshotSkin=nullptr;
        MeshComponent* SnapshotMesh=nullptr;
        const GameObjectState* SnapshotOwner=nullptr;
        std::uint64_t ComponentRetirements=0;
        // Storage follows the retained skin even when insertion changes
        // its draw index and the address of the instance indirection.
        std::uint32_t PaletteBegin=0,PaletteCapacity=0;
    };
    struct PreparedSkinBounds {
        Bounds Local;
        std::optional<RenderFrustum::Box> World;
        bool NeedsExactFallback=false;
        bool Outside=false;
    };
    struct DrawUniform {
        Mat4 Model,ViewProjection,Normal;
        Color BaseColor;
        Vector4 TextureST{1,1,0,0},ProjectionOrigin{},CardEye{},Wind{};
    };
    struct FrameUniform {Vector4 Time,CameraPosition,MainLightDirection,MainLightColor;};
    static_assert(sizeof(FrameUniform)==64);
    static constexpr std::size_t MaxDirectionalLights=4;
    static constexpr std::size_t MaxSpotShadows=4;
    struct DirectionalLight {
        Vector3 TowardsLight;
        Color Radiance;
        std::uint32_t CullingMask=0;
        LightShadowSettings Shadows;
        std::uint64_t ObjectID=0;
        WorldPoint GridOrigin;
    };
    struct LocalLight {
        Vector3 Position,Forward;
        Color Radiance;
        LightType Type;
        std::uint32_t CullingMask;
        float Range,InnerCosine,OuterCosine,OuterAngle;
        LightShadowSettings Shadows;
        std::uint64_t ObjectID,ComponentID;
        WorldPoint WorldPosition;
    };
    struct TerrainLayerUniform {
        Vector4 Tint; // W = 1 for a target layer, 0 for ordinary colour sampling.
        std::array<float,4> Mask{};
    };
    static_assert(sizeof(TerrainLayerUniform)==32);
    struct LitUniform {
        Vector4 CameraPosition;
        Vector4 Directions[MaxDirectionalLights]; // W is 1 for an active slot, 2 if it samples shadows.
        Color Radiances[MaxDirectionalLights];
        Vector4 Parameters; // Metallic, perceptual roughness, normal scale, has normal map.
        Color Emission;
        Vector4 NormalTextureST;
        Vector4 StyleParameters; // Strength, light threshold, softness, saturation.
        Color StylizedShadowTint;
        std::array<std::uint32_t,4> ClusterDraw;
        Vector4 PlanarReflection; // Strength, reciprocal main width/height, plane height.
        TerrainLayerUniform TerrainLayer;
        Vector4 Coverage; // Cutoff (-1 disabled), card mode, vertical camera tilt, leaf transmission.
        Vector4 VegetationAA;
    };
    static_assert(sizeof(LitUniform)==320,"Lit material block must match HLSL packing");
    struct MappedLitUniform {
        LitUniform Lighting;
        Vector4 ORMTextureST,TransmissionTextureST,SurfaceMapFlags;
        Color TransmissionTint;
        Vector4 ORMTextureRemapScale,ORMTextureRemapBias;
    };
    static_assert(sizeof(MappedLitUniform)==416,"Mapped Lit material block must match HLSL packing");
    struct PreparedDraw;
    struct ShadowUniform {
        Mat4 WorldToShadow[4];
        Mat4 CameraView;
        Vector4 Splits;
        Vector4 Info; // Cascade count, strength, max distance, fade start.
        Vector4 Bias[4]; // Static depth bias, world normal bias, soft PCF, dynamic atlas valid (first entry).
        Vector4 Atlas[4]; // UV scale XY and top-first tile origin ZW.
        Vector4 DynamicDepth[4]; // Clip-space Z row per cascade. XY matches the static atlas.
        Vector4 DynamicDepthBias;
        Vector4 StaticScroll[4]; // Wrapped tile-local offset for the static layer.
        Vector4 BlendStarts; // Internal radial split transition starts; zero for view-depth cascades.
    };
    static_assert(sizeof(ShadowUniform)==640,"Shadow fragment block must match HLSL packing");
    struct SpotShadowUniform {
        Mat4 WorldToShadow[MaxSpotShadows];
        Vector4 Atlas[MaxSpotShadows]; // UV scale XY, top-first tile origin ZW.
        Vector4 Parameters[MaxSpotShadows]; // Strength, depth bias, normal bias, filter tier.
        Vector4 Distance[MaxSpotShadows]; // Camera distance and fade start in metres, atlas texel XY.
    };
    static_assert(sizeof(SpotShadowUniform)==448,"Spot shadow block must match HLSL packing");
    bool RenderShadows(GRHI::ICommandBuffer&,const FrameView&,float aspect);
    // A stream offset also distinguishes a one-element resident draw from
    // the uniform path. Large palettes can still require storage without a
    // visibility stream when instancing is disabled.
    static constexpr std::size_t NoInstanceStream=static_cast<std::size_t>(-1);
    struct InstanceDraw {
        std::size_t First;
        std::uint32_t Count;
        std::size_t IndexOffset;
        bool Tinted=false;
    };
    struct InstanceStream {
        GRHI::IBuffer* Buffer=nullptr;
        std::vector<std::uint32_t> Indices;
        std::vector<std::uint32_t> Uploaded;
    };
    struct PreparedDraw {
        const DrawObject* Object=nullptr;
        MeshGPU* Mesh=nullptr;
        MeshSection Section;
        const MaterialRenderData* Material=nullptr;
        const ResourceReference* MaterialReference=nullptr;
        TextureGPU* Texture=nullptr;
        TextureGPU* NormalTexture=nullptr;
        Renderer::Material* CachedMaterial=nullptr;
        ShaderGPU* Shader=nullptr;
        bool Transparent=false;
        double DistanceSquared=0;
        std::uint64_t SectionOrdinal=0;
        std::size_t ReflectionProbeIndex=0; // One-based authored index, zero selects the global sky.
        TextureGPU* ORMTexture=nullptr;
        TextureGPU* TransmissionTexture=nullptr;
        std::uint8_t TerrainChannel=0; // One-based overlay, zero for the base or a regular draw.
        std::uint8_t LaterTerrainChannels=0;
        bool TerrainDoubleSided=false;
        std::uint8_t VegetationFade=0;
        std::uint32_t VegetationBatch=0; // One-based index of an already grouped color packet.
    };
    struct ShadowCandidate {
        const DrawObject* Object=nullptr;
        const MeshGPU* Mesh;
        Bounds World;
        std::uint32_t FirstIndex,IndexCount;
        bool DoubleSided,Instancing;
        const Material* Mask=nullptr;
        std::uint8_t VegetationFade=0;
        std::uint8_t VisibleCascades=0; // Zero leaves culling to the atlas pass.
        // Keep the hot fields beside the section. The vegetation packets
        // invalidate on a change of layout, resident address or coverage.
        bool Plant=Object&&Object->Vegetation;
        bool MirroredPlant=Plant&&Object->Negative;
        std::uint32_t PlantSlot=Plant?InstanceSlot(*Object,VegetationFade):0;
    };
    struct ShadowBatch {
        const ShadowCandidate* Caster;
        std::size_t IndexOffset;
        std::uint32_t Count=1;
    };
    bool PrepareShadowMask(const DrawObject&,const MeshSection&,const MaterialRenderData&,const Material*&,bool& pending);
    bool ShadowMasksInFlight() const;
    bool DrawShadow(GRHI::IRenderPass&,const ShadowBatch&,const Mat4&,const InstanceStream&,const FrameCamera&);
    static void AppendShadowBatch(const ShadowCandidate&,bool instancing,std::vector<ShadowBatch>&,
        std::vector<std::uint32_t>&);
    struct StaticShadowCasterKey {
        std::uint64_t ObjectID;
        const MeshGPU* Mesh;
        Mat4 Model;
        Bounds World;
        std::uint32_t FirstIndex,IndexCount;
        bool DoubleSided;
        const Material* Mask=nullptr;
        std::uint8_t VegetationFade=0;
        bool operator==(const StaticShadowCasterKey&) const;
    };
    struct ShadowRegion {
        std::uint32_t Cascade;
        GRHI::Viewport Viewport;
        Mat4 Projection;
        std::uint32_t LogicalLeft,LogicalTop;
    };
    static bool ShadowBefore(const ShadowCandidate&,const ShadowCandidate&);
    static void SortShadowCandidates(std::vector<ShadowCandidate>&);
    void MarkShadowCandidates(std::vector<ShadowCandidate>&,const RuntimeShadowMath::CasterVisibility&);
    void FilterShadowCandidates(std::vector<ShadowCandidate>&,const RuntimeShadowMath::CasterVisibility&);
    void PrepareVegetationShadows(const RuntimeShadowMath::CasterVisibility&);
    bool DrawShadowAtlas(GRHI::ICommandBuffer&,GRHI::ITexture&,const FrameView&,
        const RuntimeShadowMath::CascadeSet&,std::uint32_t tile,std::uint32_t columns,
        const std::vector<ShadowCandidate>&,InstanceStream&,std::uint32_t cascadeMask=0xF,
        const std::vector<ShadowRegion>* repair=nullptr,bool plantBatches=false);
    static bool BuildShadowRepairRegions(const Mat4*,const std::vector<Bounds>& removedBounds,
        const std::vector<Bounds>& addedBounds,const Vector4* scroll,std::uint32_t tile,std::uint32_t columns,
        std::uint32_t count,std::vector<ShadowRegion>&);
    static void AppendShadowRegion(std::vector<ShadowRegion>&,const Mat4&,std::uint32_t cascade,std::uint32_t tile,
        std::uint32_t columns,std::uint32_t left,std::uint32_t top,std::uint32_t width,std::uint32_t height,
        std::uint32_t physicalX,std::uint32_t physicalY);
    static bool AppendShadowScrollRegions(std::vector<ShadowRegion>&,std::uint32_t cascade,std::uint32_t tile,
        std::uint32_t columns,const Mat4& previous,const Mat4& current,Vector4& scroll);
    static void AppendWrappedShadowRegions(std::vector<ShadowRegion>&,const Mat4&,std::uint32_t cascade,
        std::uint32_t tile,std::uint32_t columns,int left,int top,int right,int bottom,int offsetX,int offsetY);
    GRHI::IGraphicsPipeline* PrepareShadowRepair();
    bool ClearShadowRegion(GRHI::IRenderPass&);
    GRHI::IBuffer* _ShadowRepairVertices=nullptr;
    struct InstanceVertex {Mat4 Model,Normal;};
    // Byte-addressed resident matrices fit in 25 bits. The upper seven are
    // transient coverage, so camera motion never rewrites resident transforms.
    static_assert(sizeof(InstanceVertex)>=128);
    static std::uint32_t InstanceSlot(const DrawObject& object,std::uint8_t fade) {
        return object.ResidentSlot()|(std::uint32_t(fade)<<25);
    }
    float BillboardMode(const MeshGPU& mesh) const {return _VegetationEffects.SmoothBillboards?mesh.CardMode:1.f;}
    Vector4 VegetationAA(const DrawObject& object) const {
        const auto& s=_VegetationEffects;
        return {s.DistanceAAStart,s.DistanceAAEnd,object.Vegetation?s.DistanceAAStrength:0.f,0};
    }
    void RefreshDrawSortRanks();
    bool PrepareMaterialTextures(PreparedDraw&);
    void AppendTerrainLayers(const PreparedDraw&,std::vector<PreparedDraw>&);
    const MaterialRenderData* ShadowSectionMaterial(const DrawObject&,const MeshSection&) const;
    static bool OpaqueDrawBefore(const PreparedDraw&,const PreparedDraw&);
    static bool SameInstanceMaterial(const PreparedDraw&,const PreparedDraw&);
    bool PrepareInstanceTints(GRHI::ICommandBuffer&,bool rebuild);
    static bool SameInstanceState(const PreparedDraw&,const PreparedDraw&);
    static bool PriorityAndDepthBefore(const PreparedDraw&,const PreparedDraw&);
    static void SortPrepared(const std::vector<PreparedDraw>&,std::vector<std::size_t>& order);
    void PrepareInstanceBatches(const std::vector<PreparedDraw>&,bool enabled,
        std::vector<InstanceDraw>&,std::vector<std::uint32_t>&) const;
    static InstanceVertex ResidentTransform(const DrawObject&);
    bool UploadResidentInstances(GRHI::ICommandBuffer&);
    bool UploadSkinPalettes(GRHI::ICommandBuffer&);
    bool UploadInstanceStream(GRHI::ICommandBuffer&,InstanceStream&);
    bool PrepareSingleInstanceIndices();
    std::uint32_t BindResidentInstances(GRHI::IRenderPass&,const DrawObject&,const InstanceStream&,
        std::size_t indexOffset) const;
    bool PrepareColorInstances(GRHI::ICommandBuffer&,const FrameView&);
    bool ExtractPlanarObjects(const FrameView&,const Renderer& source);
    bool RenderPlanarReflection(GRHI::ICommandBuffer&,const FrameView&,std::uint32_t width,std::uint32_t height,
        const RenderEnvironment::Uniform&,const EnvironmentGPU*,const EnvironmentGPU*);
    bool IsPlanarReceiver(const PreparedDraw&,const PlanarReflectionSettings&,Vector3 eye) const;
    bool UsesPlanarReflection(const PreparedDraw&) const;
    void BindPlanarReflection(GRHI::IRenderPass&,const PreparedDraw&,LitUniform&);
    bool DrawPrepared(GRHI::IRenderPass&,const std::vector<PreparedDraw>&,const FrameView&,const MeshProjection&,
        GRHI::TextureFormat,const std::vector<DirectionalLight>&,const RenderEnvironment::Uniform&,const EnvironmentGPU*);
    bool DrawBuiltin(GRHI::IRenderPass&,const PreparedDraw&,const FrameView&,const MeshProjection&,
        GRHI::TextureFormat,const std::vector<DirectionalLight>&,const RenderEnvironment::Uniform&,const EnvironmentGPU*,
        std::size_t firstInstance,std::uint32_t instanceCount,bool depthOnly=false,bool overdraw=false,bool tinted=false);
    void InvalidateInstanceUploads();
    void ClearInstanceBuffers();
    bool ExtractLights(IScene*,std::vector<DirectionalLight>&);
    struct ClusterResources {
        std::unique_ptr<GRHI::IBuffer> Lights,Masks,Empty;
        std::vector<std::unique_ptr<GRHI::IBuffer>> Levels;
        std::unique_ptr<GRHI::IComputePipeline> First,Reduce,Cull;
        std::unique_ptr<GRHI::ISampler> Nearest;
        std::unique_ptr<GRHI::ITexture> Overdraw;
        std::unique_ptr<GRHI::IBuffer> PrepassSnapshot;
        std::unique_ptr<GRHI::IComputePipeline> CopyPrepass;
        std::vector<std::uint32_t> SourceIndices;
        // Initialized prefix of this view's Lights buffer, in GPU byte order.
        std::vector<std::uint8_t> LightTable;
        bool Active=false;
    } _Clusters;
    bool PrepareClusters(GRHI::ICommandBuffer&,const FrameView&,const MeshProjection&,GRHI::ITexture&,
        const RenderEnvironment::Uniform&);
    bool DrawClusterDebug(GRHI::IRenderPass&,const FrameView&,GRHI::ITexture&,GRHI::TextureFormat);
    void BindClusterLights(GRHI::IRenderPass&,const DrawObject&,bool prepass,std::uint32_t slot) const;
    void BindClusterBuffers(GRHI::IRenderPass&) const;
    static std::array<std::uint32_t,4> ClusterDraw(const DrawObject&,bool prepass);
    void PrepareIndirectLighting(const EnvironmentLightingSettings&,RenderEnvironment::Uniform&);
    const IndirectAtlasGPU& IndirectAtlas(const std::vector<ResourceKey>&);
    bool UsesIndirectLighting(const PreparedDraw&) const;
    void BindIndirectLighting(GRHI::IRenderPass&,const PreparedDraw&,RenderEnvironment::Uniform&);
    void PrepareReflectionProbes(const FrameView&,const EnvironmentLightingSettings&);
    GRHI::ITexture* BlackEnvironmentCube();
    bool BindSpatialEnvironment(GRHI::IRenderPass&,const PreparedDraw&,const EnvironmentLightingSettings&,
        const EnvironmentGPU*,RenderEnvironment::Uniform&);
    LitUniform MakeLitUniform(const FrameView&,const PreparedDraw&,const std::vector<DirectionalLight>&);
    RenderFrustum::Box DrawBounds(const DrawObject&,const MeshGPU&) const;
    bool RenderSpotShadows(GRHI::ICommandBuffer&,const FrameView&,const Renderer* reflection=nullptr);
    // Keep this uniform layout equal to Preview.hlsl. Larger skins use vertex storage.
    static constexpr std::size_t SkinUniformBoneCount=128;
    struct SkinUniform { Mat4 Bones[SkinUniformBoneCount]; };
    static bool RequiresSkinStorage(const DrawObject& object) {
        return object.SkinMatrices.size()>SkinUniformBoneCount;
    }
    struct DebugVertex {Vector3 Position;Color Tint;};
    struct DebugBatch {std::vector<DebugVertex> Vertices;bool Triangles=false,DepthTest=false;};
    struct UIBatch {
        GRHI::ITexture* Texture;
        GRHI::ISampler* Sampler;
        std::uint32_t FirstVertex,VertexCount;
    };
    struct UIFont {
        FontRenderData Data;
        std::string Error;
        std::uint64_t ResourceRevision=0;
    };
    bool PrepareUI(IScene&,std::uint32_t width,std::uint32_t height,std::uint64_t previewObjectID,Vector2 gameViewportSize);
    bool DrawUI(GRHI::IRenderPass&,GRHI::TextureFormat color,GRHI::TextureFormat depth);
    bool PrepareUIScreenDebug(GRHI::ICommandBuffer&,Vector2 viewport,const UIDebugDrawList&);
    bool DrawUIScreenDebug(GRHI::IRenderPass&,GRHI::TextureFormat color,GRHI::TextureFormat depth);
    bool InitializeSamples();
    bool InitializeUIFallback();
    const FontRenderData* UIFontData(const ResourceReference&);
    GRHI::IGraphicsPipeline* UIPipeline(GRHI::TextureFormat color,GRHI::TextureFormat depth);
    void ClearUIDraws();
    bool Initialize();
    bool Extract(const FrameView& view,std::vector<DrawObject>& objects);
    bool InsertAttachedMeshes(const Scene& scene);
    struct SceneTransformBranch;
    SceneTransformBranch& BindDrawBranch(const GameObjectState& node,CachedRenderObjectTransform* transform);
    DrawObject ExtractMeshDraw(IGameObject& object,const IMeshComponent& mesh,const IMeshRendererComponent& renderer,
                               const RenderObjectTransform& transform,bool inactive);
    bool RefreshStreamCells(WorldPoint eye);
    bool LayoutResidentInstances(bool streaming);
    bool UpdateSceneObjects(const Scene& scene,const std::vector<RenderObjectChange>& changes,std::vector<DrawObject>& objects);
    bool RefreshDrawObjects(const Scene& scene,std::vector<DrawObject>& objects,bool meshChanges,bool rendererChanges);
    bool UpdateDrawTransform(DrawObject& object,const Mat4d& model,const RenderFrustum::Frustum& frustum);
    bool UpdateDrawTransform(DrawObject& object,const RenderObjectTransform& transform,const RenderFrustum::Frustum& frustum);
    bool UpdateDrawMesh(DrawObject& object,const IGameObject& node);
    bool UpdateDrawRenderer(DrawObject& object,const IGameObject& node);
    void SetDrawTransform(DrawObject& object,const RenderObjectTransform& transform);
    bool RefreshSceneBindings(const Scene& scene);
    bool AppendVegetation(VegetationCell&,const TerrainVegetationData&,const IGameObject&,const Mat4d& world);
    bool MoveVegetation(VegetationCell&,const Mat4d& world,const RenderFrustum::Frustum&);
    void PrepareVegetationCells(const RenderFrustum::Frustum&,WorldPoint cameraPosition);
    void PrepareDraws(const FrameView&,const Mat4& viewProjection);
    void RefreshSkinPoses(const Scene& scene,const RenderFrustum::Frustum& frustum);
    void RefreshSkinPose(SkinnedDrawState& skin,const Scene& scene,bool matchingScene,const RenderFrustum::Frustum& frustum);
    void ApplySkinPose(SkinnedDrawState& skin,MeshComponent* component,SkinnedMeshRendererComponent* overrideSkin,
        std::optional<std::span<const Mat4>> palette,const RenderFrustum::Frustum& frustum,const PreparedSkinBounds* prepared=nullptr);
    static bool IsSameSkinPose(const DrawObject& object,const SkinnedDrawState& skin,std::span<const Mat4> palette,
        const SkinnedMeshRendererComponent* overrideSkin);
    static bool HasCachedSkinBounds(const MeshGPU& mesh,const SkinnedMeshRendererComponent* overrideSkin);
    MeshGPU* Mesh(const ResourceReference& reference,bool vegetation=false,bool captureSurface=false);
    void PrepareVegetationLODs(const ResourceReference&,MeshGPU&);
    void PrepareMeshGeometry(MeshGPU& mesh);
    static bool BuildMorphSource(MeshGPU&);
    static bool CaptureAppearance(DrawObject&,const IMeshRendererComponent&);
    Material* ResolveAppearance(DrawObject&,std::uint32_t,Material*);
    void ResolveMorph(DrawObject&,const MeshGPU&,bool measure=false);
    bool ResolveGeometry(DrawObject&,const MeshGPU&,bool measure=false);
    bool CaptureSurfaceBase(const MeshGPU&,const MeshRenderData&);
    bool LoadSurfaceBase(const MeshGPU&,const DrawObject&);
    bool ResolveSurface(DrawObject&,const MeshGPU&,const std::shared_ptr<MorphShape>& previous,bool measure,std::string&);
    static Vector3 SurfacePosition(const SurfaceShape&,std::uint32_t);
    static std::unique_ptr<MorphSource::ExactQuery>& SurfaceQuery(SurfaceShape&);
    bool RecordShape(GRHI::ICommandBuffer&,const std::shared_ptr<MorphShape>&,MorphSubmission&);
    bool RecordSurface(GRHI::ICommandBuffer&,const std::shared_ptr<MorphShape>&,MorphSubmission&);
    std::unique_ptr<GRHI::IComputePipeline> _SurfacePipeline;
    static Vector3 MorphPosition(const MeshGPU&,const MorphShape*,std::uint32_t);
    bool RecordMorph(GRHI::ICommandBuffer&,const DrawObject&);
    bool RecordMorphDraws(GRHI::ICommandBuffer&);
    std::unique_ptr<GRHI::IComputePipeline> _MorphPipeline;
    std::optional<MorphSubmission>* _MorphSubmission=nullptr;
    bool _HasMorphs=false,_HasShaderSkin=false,_AnimatedShadowShader=false;
    std::uint64_t _MorphPeakBytes=0;
    void ApplyMeshPreviews(std::span<const RenderMeshPreview> previews);
    ColliderMeshWire* ColliderMesh(IColliderComponent& collider,const ResourceReference& reference,bool convex,const Mat4& relative);
    TextureGPU* Texture(const ResourceReference& reference,bool* pending=nullptr);
    GRHI::ITexture* UploadPreparedTexture(const TextureRenderData&,std::string&);
    GRHI::ISampler* CreateTextureSampler(const SamplerSettings&);
    TextureGPU* MaterialTexture(Material&,bool normal,bool& pending);
    void PrepareRenderPreloads(bool enablePrefetch);
    TextureGPU* PreloadTexture(const ResourceReference&,bool enablePrefetch);
    void BeginTexturePrefetchFrame(bool enabled);
    void EndTexturePrefetchFrame();
    bool PrefetchTexture(const ResourceReference&,bool visible);
    void PredictMaterialTextures(Material&);
    bool _TexturePrefetchEnabled=false,_HasPrefetchLease=false;
    std::uint64_t _SeenTexturePrefetchRevision=0;
    Material* MaterialData(const ResourceReference& reference);
    ShaderGPU* Shader(const ResourceReference& reference);
    bool PrepareShaderMaterial(Material& material,ShaderGPU& shader);
    bool PrepareSkinnedShader(ShaderGPU&);
    static void SetCoverageBlend(GRHI::GraphicsPipelineDesc&);
    GRHI::IGraphicsPipeline* ShaderPipeline(const ResourceReference&,ShaderGPU&,GRHI::TextureFormat,bool negative,
        const ShaderVertexLayout&,bool depthOnly=false,bool overdraw=false);
    bool DrawShaderMaterial(GRHI::IRenderPass&,const Material&,ShaderGPU&,const MeshGPU&,const ResourceReference&,
        const MeshSection&,const DrawObject&,const MeshProjection&,GRHI::TextureFormat,bool depthOnly=false,bool overdraw=false,bool shadow=false);
    GRHI::IGraphicsPipeline* Pipeline(const PipelineKey& key);
    GRHI::IBuffer* SkinVertexInput(PipelineKey&,const MeshGPU&) const;
    void PreparePackedSkinVertexStream(MeshGPU&);
    GRHI::ITexture* DepthTarget(std::uint32_t width,std::uint32_t height);
    GRHI::ITexture* HDRTarget(std::uint32_t width,std::uint32_t height);
    unsigned PrepareSceneSampling(AntiAliasingMode,std::uint32_t width,std::uint32_t height,bool preserveDepth);
    GRHI::IGraphicsPipeline* FullscreenPipeline(PreviewShader vertex,PreviewShader fragment,
        GRHI::TextureFormat color,GRHI::TextureFormat depth);
    bool ResolveHDR(GRHI::IRenderPass&,GRHI::TextureFormat color,GRHI::TextureFormat depth,
                    const EnvironmentLightingSettings&,bool preserveDepth);
    const EnvironmentGPU* Environment(const ResourceReference&,bool loadSky=true);
    GRHI::ISampler* EnvironmentSampler();
    GRHI::ITexture* _IndirectLightingAtlas=nullptr; // Borrowed during the current view render.
    bool DrawGrid(GRHI::IRenderPass& pass,const Mat4& viewProjection,GRHI::TextureFormat format);
    bool DrawSky(GRHI::IRenderPass&,const FrameView&,GRHI::TextureFormat,float aspect,
        const std::vector<DirectionalLight>&,const EnvironmentGPU*);
    struct SkyVertexParameters {Vector4 Right,Up,Forward,Projection;};
    void DrawEnvironmentSkyOverlays(GRHI::IRenderPass&,const FrameView&,GRHI::TextureFormat,const SkyVertexParameters&);
    bool DrawWeatherLightning(GRHI::IRenderPass&,const FrameView&,const Mat4&,GRHI::TextureFormat);
    GRHI::ITexture* WeatherCloudTexture();
    void PrepareWeatherView(const FrameView&,RenderEnvironment::Uniform&);
    bool PrepareDebug(const DebugDrawList* draw,std::vector<DebugBatch>& batches);
    bool DrawDebug(GRHI::IRenderPass& pass,const Mat4& viewProjection,GRHI::TextureFormat format,
                   const std::vector<DebugBatch>& batches,std::vector<GRHI::IBuffer*>& buffers);
    bool BeginQuery(IScene* scene);
    bool QueryObject(IScene* scene,std::uint64_t objectID,IGameObject*& object,MeshGPU*& mesh,Mat4d& model);
    struct MeshRayQuery;
    void PickVegetation(const TerrainVegetationData&,const Mat4d& world,std::uint64_t owner,
        const VegetationCell* resident,const Scene&,MeshRayQuery&);
    std::optional<std::span<const Mat4>> SkinMatrices(IGameObject& object,const MeshGPU& mesh,
        std::vector<Mat4>& scratch,SkinnedMeshRendererComponent** overrideSkin=nullptr,
        SkinnedMeshRendererComponent* snapshotSkin=nullptr);
    bool SkinPoseBounds(const MeshGPU& mesh,std::span<const Mat4> matrices,Bounds& bounds,const MorphShape* shape=nullptr);
    static bool TryConservativeSkinPoseBounds(const MeshGPU& mesh,std::span<const Mat4> matrices,Bounds& bounds) noexcept;
    bool PosedPositions(IGameObject& object,const MeshGPU& mesh,std::vector<Vector3>& positions);
    bool PosedPositions(const MeshGPU& mesh,std::span<const Mat4> matrices,std::vector<Vector3>& positions,const MorphShape* shape=nullptr);
    void SyncRevision();
    void ClearResources();
    void Diagnostic(const std::string& error);
    bool Fail(const std::string& error);
    std::string DeviceError(const std::string& operation) const;
    Runtime& _Runtime;
    WeatherState _Weather;
    EnvironmentSnapshot _Environment;
    Vector4 _SkyFlash;
    bool _WeatherSkyEnabled=false,_WeatherLightingEnabled=false,_HasSkyOverlays=false;
    GRHI::IDevice& _Device;
    GRHI::ISurface* _Surface=nullptr;
    GRHI::ITexture* _ColorTarget=nullptr;
    // An auxiliary color view owns visibility/batches and borrows this view's
    // prepared shadow atlases. It shares meshes, materials and pipelines.
    std::unique_ptr<Renderer> _PlanarCapture;
    std::unique_ptr<GRHI::ITexture> _PlanarColor;
    const Renderer* _PlanarShadowSource=nullptr;
    Vector4 _PlanarParameters;
    IRuntimeResourceProvider& _Resources;
    RenderResourceLease _ResourceLease;
    RenderResourceCache& _ResourceCache;
    std::map<ResourceKey,MeshGPU>& _Meshes;
    std::map<std::uint64_t,std::unique_ptr<MeshPreviewGPU>> _MeshPreviews;
    const MeshGPU* _OutlinedMesh=nullptr;
    std::vector<std::pair<std::uint32_t,std::uint32_t>> _OutlineEdges;
    std::map<std::pair<std::uint64_t,std::uint64_t>,ColliderMeshWire> _ColliderMeshes;
    std::uint64_t _ColliderBackendRevision=0;
    std::map<ResourceKey,TextureGPU>& _Textures;
    std::map<ResourceKey,Material>& _Materials;
    std::map<ResourceKey,ShaderGPU>& _UserShaders;
    std::map<ShaderPipelineKey,GRHI::IGraphicsPipeline*>& _ShaderPipelines;
    std::map<PipelineKey,GRHI::IGraphicsPipeline*>& _Pipelines;
    std::vector<DrawObject> _SceneObjects;
    std::unordered_map<std::uint64_t,std::size_t> _SceneObjectIndices;
    TerrainVegetationStream _VegetationStream;
    VegetationEffectsSettings _VegetationEffects;
    Vector4 _VegetationWind{}; // Horizontal shear XZ, time phase, enabled.
    std::unordered_map<std::uint64_t,VegetationCell> _VegetationCells;
    // These caches contain only CPU packets owned by this renderer. Their
    // borrowed addresses follow the vegetation layout, not moving actors.
    struct VegetationPackets {
        // Per-section identity stays in traversal order. The texture and
        // material packet is shared by all ready instances of a state.
        struct ColorInstance {
            const DrawObject* Object;
            const ResourceReference* Material;
            std::uint32_t Source,Section,Slot;
        };
        std::vector<ColorInstance> Color;
        std::vector<PreparedDraw> ColorSources;
        std::vector<std::size_t> ColorOrder;
        std::vector<InstanceDraw> ColorBatches;
        std::vector<std::uint32_t> ColorSlots;
        // Stable built-in opaque state. Visibility, resident slot and the
        // complementary coverage of a transition are per-instance data.
        struct ColorKey {
            MeshGPU* Mesh;
            const MaterialRenderData* Material;
            std::uint32_t First,Count;
            std::uint8_t Layer;
            bool Negative,Receive;
            bool operator==(const ColorKey&) const =default;
        };
        struct ColorHash {
            std::size_t operator()(const ColorKey& k) const noexcept {
                auto value=std::hash<MeshGPU*>{}(k.Mesh);
                value=value*31+std::hash<const MaterialRenderData*>{}(k.Material);
                return ((value*31+k.First)*31+k.Count)*1031+k.Layer*4+k.Negative*2+k.Receive;
            }
        };
        struct ColorState {
            std::vector<std::size_t> Visible;
            std::uint32_t Source=0;
            TextureGPU* Base=nullptr;
            TextureGPU* Normal=nullptr;
            TextureGPU* ORM=nullptr;
            TextureGPU* Transmission=nullptr;
            bool Ready=false;
        };
        using ColorTable=std::unordered_map<ColorKey,ColorState,ColorHash>;
        ColorTable ColorStates;
        // A part shares mesh sections, material references and layer. The
        // six variants cover three mesh levels with either winding. Learn
        // only from a complete draw, preserving the regular first-use path.
        struct SectionBinding {
            ColorState* State;
            const ResourceReference* Reference;
            Material* CachedMaterial;
        };
        struct GeometryBinding {
            MeshGPU* Mesh=nullptr;
            std::vector<SectionBinding> Sections;
        };
        struct PartBinding {
            std::array<GeometryBinding,6> Variants;
            bool PendingPrediction=false,Resolved=false;
        };
        std::vector<PartBinding> Bindings;
        struct VisibilityBlock {
            VegetationCell* Cell;
            std::size_t First,End;
            bool Changed=false;
        };
        std::vector<VisibilityBlock> Visibility;
        std::vector<ColorState*> VisibleStates;
        bool CanGroup=false;
        std::uint32_t Visible=0,Skipped=0,Plants=0;
        TerrainVegetationLODStatistics LOD{};
        std::uint64_t PrefetchRevision=0;
        bool ColorKnown=false,PrefetchEnabled=false;
        // LOD changes in one cell leave all other section arrays in place.
        // Batch pointers are borrowed only until the next invalidation.
        struct CasterCell {
            std::vector<ShadowCandidate> Sections;
            bool Hidden=false;
        };
        std::vector<CasterCell> CasterCells;
        std::size_t SectionCount=0;
        std::vector<Bounds> PreviousWorld;
        std::vector<std::uint32_t> PreviousPrimaryIndices;
        std::vector<std::size_t> CasterOrder;
        std::vector<const ShadowCandidate*> VisibleCasters;
        struct CascadeBatches {
            std::vector<ShadowBatch> Batches;
            std::vector<std::uint32_t> Slots;
        };
        std::array<CascadeBatches,4> Cascades;
        std::vector<std::uint32_t> PrimaryIndices;
        bool InPrimaryJournal=false;
        RuntimeShadowMath::CasterDepthCache Depth;
        std::uint32_t LightMask=0;
        bool CastersKnown=false,Billboards=false,Clipped=false,FilteredKnown=false;
        FrameCamera Camera{};
        float Aspect=0;
        LightShadowSettings Settings{};
        Mat4 Projections[4];
        const DrawObject* Objects=nullptr;
        WorldPoint Origin{};
        bool CasterCellsKnown=false;
        void InvalidateSelection() {ColorKnown=CastersKnown=FilteredKnown=false;}
        void Invalidate() {InvalidateSelection();CasterCellsKnown=false;}
    } _PlantPackets;
    struct StreamHost {std::uint64_t ID;std::size_t First;};
    std::vector<StreamHost> _StreamHosts;
    std::vector<DrawObject> _StreamScratch;
    struct SceneTransformBranch {
        const GameObjectState* Node=nullptr;
        SceneTransformBranch* FirstChild=nullptr;
        SceneTransformBranch* NextSibling=nullptr;
        CachedRenderObjectTransform* SharedTransform=nullptr;
        std::optional<std::size_t> DrawIndex;
        VegetationCell* Vegetation=nullptr;
        std::uint64_t VisitedRevision=0;
    };
    std::unordered_map<std::uint64_t,SceneTransformBranch> _SceneTransformBranches;
    std::vector<DirectionalLight> _SceneLights;
    std::vector<LocalLight> _LocalLights;
    std::uint64_t _LightGeneration=1;
    struct ReflectionProbeBinding {const EnvironmentGPU* Resource=nullptr;bool Resolved=false;};
    std::vector<ReflectionProbeSettings> _ReflectionProbeSettings;
    std::vector<ReflectionProbeBinding> _ReflectionProbeBindings;
    std::uint64_t _ReflectionProbeGeneration=1,_ReflectionProbeEnvironmentGeneration=0;
    std::vector<std::uint64_t> _LightObjectIDs;
    std::unordered_set<std::uint64_t> _LightTransformSources;
    FrameUniform _ShaderFrame;
    std::vector<PreparedDraw> _PreparedDraws;
    std::vector<PreparedDraw> _VisibleDrawScratch;
    // Scratch only for mixed instanced views. All entries refer to this
    // PrepareDraws invocation, never to a previous resource generation.
    struct OrdinaryPackets {
        struct Entry {
            const DrawObject* Object;
            const ResourceReference* Reference;
            std::size_t Source,Next;
        };
        struct Bucket {std::size_t Head,Tail;};
        std::size_t Expected=0;
        std::vector<Entry> Sequence;
        std::vector<Bucket> Buckets;
    };
    std::unique_ptr<OrdinaryPackets> _OrdinaryPackets;
    std::vector<std::size_t> _OpaqueDrawOrder,_VisibleOpaqueSlots,_VisibleTransparentSlots,_VisibleOrdinarySlots;
    bool _OpaqueDrawOrderKnown=false;
    std::vector<SkinnedDrawState> _SkinnedDraws;
    std::vector<Mat4> _SkinScratch;
    void RebaseDraw(DrawObject& draw);
    void SetRenderSpace(RenderSpace);
    RenderSpace _Space{};
    Mat4 _PreparedViewProjection;
    FrameCamera _PreparedCamera;
    MaterialRenderData _DefaultMaterial;
    bool _PreparedKnown=false;
    std::uint32_t _PreparedVisible=0,_PreparedSkipped=0,_PreparedVisiblePlants=0;
    bool _VegetationLODEnabled=true;
    WorldPoint _PreparedVegetationCamera;
    TerrainVegetationLODStatistics _VegetationLODStats,_PreparedVegetationLOD;
    std::string _PreparedDiagnostic;
    std::size_t _SortedMeshCount=0,_SortedMaterialCount=0;
    std::uint64_t _ObjectSceneID=0,_ObjectSceneRevision=0,_ObjectAuthoringBatch=0,_LightSceneID=0,_LightSceneRevision=0;
    std::uint64_t _ObjectAuthoringRevision=0,_SnapshotNodeRetirements=0;
    std::uint32_t _ObjectCullingMask=0,_ExtractionSkipped=0;
    bool _ObjectSnapshotKnown=false,_LightSnapshotKnown=false;
    std::string _ExtractionDiagnostic,_LightDiagnostic;
    std::map<std::pair<std::uint32_t,std::uint32_t>,Depth> _Depths;
    std::unique_ptr<GRHI::ITexture> _HDRTarget;
    std::unique_ptr<GRHI::ITexture> _SupersampledDepth;
    unsigned _SceneSampleRows=0; // Zero is native, otherwise X has two samples.
    GRHI::IShader* (&_Shaders)[CachedPreviewShaderCount];
    GRHI::ITexture* _ShadowAtlas=nullptr;
    GRHI::ITexture* _DynamicShadowAtlas=nullptr;
    GRHI::ISampler* _ShadowSampler=nullptr;
    std::uint32_t _ShadowResolution=0;
    std::size_t _ShadowLightIndex=static_cast<std::size_t>(-1);
    ShadowUniform _ShadowUniform;
    FrameCamera _ShadowCamera;
    LightShadowSettings _ShadowSettings;
    Vector3 _ShadowDirection;
    WorldPoint _ShadowGridOrigin;
    std::uint32_t _ShadowLightMask=0;
    std::uint64_t _ShadowPreviewObjectID=0;
    std::vector<StaticShadowCasterKey> _StaticShadowCasters;
    std::vector<std::pair<std::uint64_t,Bounds>> _PrimaryShadowCasterBounds;
    std::unordered_set<std::uint64_t> _StaticShadowTransformObjects;
    std::vector<ShadowCandidate> _StaticShadowCandidates;
    std::vector<Bounds> _StaticShadowBounds;
    std::vector<DrawObject*> _DynamicShadowObjects;
    float _ShadowAspect=0;
    std::uint64_t _ShadowSceneID=0,_ShadowSceneRevision=0,_ShadowSkinPoseRevision=0;
    std::uint64_t _ShadowLightObjectID=0,_ShadowLightComponentID=0,_ShadowRefreshRevision=0;
    // An incomplete atlas may only be shown for the exact same view and
    // pending set. Never use its missing casters for incremental repairs.
    std::vector<ResourceReference> _PendingShadowMasks;
    bool _ShadowValid=false,_ShadowRecorded=false,_ShadowNavigationApproximate=false,_DynamicShadowReceiverCulled=false;
    bool _ShadowHasBillboards=false,_PrimaryShadowReceiverCulled=false;
    GRHI::ITexture* _SpotShadowAtlas=nullptr;
    SpotShadowUniform _SpotShadowUniform;
    struct SpotShadowCacheKey {
        std::uint64_t ObjectID=0,ComponentID=0,Refresh=0;
        std::uint32_t Edge=0,CullingMask=0;
        Mat4 Projection;
        bool HasBillboards=false,MaskPending=false;
    };
    std::array<SpotShadowCacheKey,MaxSpotShadows> _SpotShadowKeys{};
    std::array<std::uint32_t,MaxSpotShadows> _SpotShadowIndices{};
    std::array<std::vector<StaticShadowCasterKey>,MaxSpotShadows> _SpotShadowCasters;
    std::uint64_t _SpotShadowSceneID=0,_SpotShadowSceneRevision=0,_SpotShadowSkinPoseRevision=0;
    std::uint32_t _SpotShadowViewMask=0,_SpotShadowTileStride=0;
    std::size_t _SpotShadowCount=0;
    bool _SpotShadowValid=false,_SpotShadowRecorded=false,_SpotShadowHasSkinned=false;
    FrameCamera _SpotShadowCamera;
    GRHI::IBuffer* _InstanceTransformsBuffer=nullptr;
    GRHI::IBuffer* _SingleInstanceIndicesBuffer=nullptr;
    GRHI::IBuffer* _SkinPaletteOffsetsBuffer=nullptr;
    GRHI::IBuffer* _SkinPaletteBuffer=nullptr;
    std::vector<std::uint32_t> _SkinPaletteOffsets;
    struct InstanceBoneMatrix {
        float Row0[4],Row1[4],Row2[4];
    };
    static_assert(sizeof(InstanceBoneMatrix)==48);
    static void PackSkinMatrices(const Mat4* source,InstanceBoneMatrix* destination,std::uint32_t count) noexcept;
    struct SkinPalettePackRange {
        std::size_t ObjectIndex;
        std::uint32_t Begin,Count;
    };
    std::vector<SkinPalettePackRange> _SkinPalettePackRanges;
    std::vector<InstanceBoneMatrix> _SkinPaletteMatrices;
    bool _SkinPaletteLayoutDirty=true;
    bool _SkinPaletteRemap=false;
    bool _HasStorageSkin=false;
    std::vector<InstanceVertex> _InstanceTransforms;
    struct ResidentRange {std::uint32_t First,Count;};
    std::unordered_map<std::uint64_t,ResidentRange> _ResidentRanges;
    std::size_t _ResidentSlots=0;
    std::vector<std::uint8_t> _ResidentWritten;
    std::vector<std::uint32_t> _ChangedInstanceTransforms;
    std::vector<InstanceDraw> _ColorInstanceDraws;
    GRHI::IBuffer* _TintBuffer=nullptr;
    std::vector<Color> _InstanceTints;
    bool _TintDirty=false,_HasMaterialOverrides=false;
    std::uint32_t _TintBatches=0,_TextureSplits=0,_ParameterSplits=0,_ShaderSplits=0;
    InstanceStream _ColorInstances,_StaticShadowInstances,_DynamicShadowInstances,_SpotShadowInstances;
    bool _InstanceTransformsDirty=true,_InstanceFrameSubmitted=true;
    bool _ColorInstanceBatchesKnown=false,_ColorInstancingEnabled=false;
    GRHI::ITexture*& _White;
    GRHI::ISampler*& _DefaultSampler;
    GRHI::IBuffer*& _Grid;
    std::uint32_t& _GridVertices;
    GRHI::IShader* _UIVertex=nullptr;
    GRHI::IShader* _UIFragment=nullptr;
    GRHI::ITexture* _UIFallbackAtlas=nullptr;
    FontRenderData _UIFallback;
    std::map<ResourceKey,UIFont> _UIFonts;
    std::map<std::pair<GRHI::TextureFormat,GRHI::TextureFormat>,GRHI::IGraphicsPipeline*> _UIPipelines;
    GRHI::IBuffer* _UIBuffer=nullptr;
    struct ScreenGeometry {
        std::unique_ptr<GRHI::IBuffer> Buffer;
        std::vector<UIDebugTriangle> Triangles;
        Vector2 Viewport{};
        bool Submitted=false;
    };
    std::unique_ptr<ScreenGeometry> _ScreenGeometry;
    std::vector<UIBatch> _UIBatches;
    std::uint64_t _UISceneID=0,_UISceneRevision=0,_UIResourceRevision=0,_UIViewportRevision=0;
    std::uint64_t _UIPreviewObjectID=0;
    Vector2 _UIPreviewGameSize;
    std::uint32_t _UIWidth=0,_UIHeight=0;
    std::string _UIDiagnostic;
    std::uint64_t _ResourceGeneration=0,_Frame=0;
    bool _Rendering=false;
    bool _GpuTimingRequested=false;
    std::unique_ptr<GpuTimingQueue> _GpuTiming;
    void TagGpuPass(GpuStage stage) const noexcept {
        // A capture records into its parent's command, never a second query.
        const auto* owner=_PlanarShadowSource?_PlanarShadowSource:this;
        if(owner->_GpuTiming)owner->_GpuTiming->Tag(_PlanarShadowSource?GpuStage::Reflection:stage);
    }
    RenderStatistics _Statistics;
    RenderedCamera _RenderedCamera;
    bool _HasRenderedCamera=false;
    bool _PixelsReady=false;
    bool _LinearCaptureReady=false;
    StaticFlags _ObjectRequiredStaticFlags=StaticFlags::None;
    std::string _Error;
};
}
