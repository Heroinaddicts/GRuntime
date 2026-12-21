#pragma once
#include "RuntimeRenderer.h"
#include <deque>
#include <future>
#include <optional>

namespace GRuntime {
// GPU resources belong to a Runtime/device/provider, not to a camera or window.
// No scene nodes, camera data, shadow maps or instance streams live here.
class RenderResourceCache final {
public:
    RenderResourceCache(GRHI::IDevice& device,IRuntimeResourceProvider& provider)
        :Device(device),Provider(provider) {}
    ~RenderResourceCache();
    RenderResourceCache(const RenderResourceCache&)=delete;
    RenderResourceCache& operator=(const RenderResourceCache&)=delete;
    void Synchronize();

    GRHI::IDevice& Device;
    IRuntimeResourceProvider& Provider;
    std::size_t Leases=0;
    std::uint64_t Generation=0;
    std::map<Renderer::ResourceKey,Renderer::MeshGPU> Meshes;
    std::map<Renderer::ResourceKey,Renderer::TextureGPU> Textures;
    std::map<Renderer::ResourceKey,Renderer::EnvironmentGPU> Environments;
    std::map<std::vector<Renderer::ResourceKey>,Renderer::IndirectAtlasGPU> IndirectAtlases;
    std::uint64_t IndirectAtlasAccess=0;
    std::map<Renderer::ResourceKey,Renderer::Material> Materials;
    std::map<Renderer::ResourceKey,Renderer::ShaderGPU> UserShaders;
    std::map<Renderer::ShaderPipelineKey,GRHI::IGraphicsPipeline*> ShaderPipelines;
    std::map<Renderer::PipelineKey,GRHI::IGraphicsPipeline*> Pipelines;
    GRHI::IShader* Shaders[CachedPreviewShaderCount]{};
    std::map<std::tuple<PreviewShader,GRHI::TextureFormat,GRHI::TextureFormat>,GRHI::IGraphicsPipeline*> FullscreenPipelines;
    std::unique_ptr<GRHI::ISampler> EnvironmentSampler;
    std::unique_ptr<GRHI::ISampler> SkyPanoramaSampler;
    std::unique_ptr<GRHI::ITexture> BlackEnvironment;
    std::unique_ptr<GRHI::ITexture> WeatherCloudTexture;
    std::unique_ptr<GRHI::ISampler> WeatherCloudSampler;
    std::map<GRHI::TextureFormat,std::unique_ptr<GRHI::IGraphicsPipeline>> WeatherBoltPipelines;
    std::uint64_t EnvironmentGeneration=1;
    GRHI::ITexture* White=nullptr;
    GRHI::ISampler* DefaultSampler=nullptr;
    GRHI::IBuffer* Grid=nullptr;
    std::uint32_t GridVertices=0;
    struct TextureRequest {
        ResourceReference Reference;
        std::uint64_t Revision;
        TexturePrefetchSource Source;
        bool Visible=false;
    };
    struct TextureReadResult {
        TextureRequest Request;
        ByteBuffer Pixels;
    };
    std::deque<TextureRequest> TextureRequests;
    std::optional<TextureRequest> TextureReading;
    std::future<TextureReadResult> TextureRead;
    std::optional<TextureReadResult> TextureUploading;
    GRHI::ITexture* TextureUploadTarget=nullptr;
    std::size_t TextureUploadSubresource=0;
    std::uint32_t TextureUploadRow=0;
    std::map<Renderer::ResourceKey,std::uint64_t> TexturePrefetchFailures;
    std::uint64_t TexturePrefetchRevision=0;
private:
    void ClearPreparedResources();
    std::uint64_t _Revision=0;
    bool _RevisionKnown=false;
};
}
