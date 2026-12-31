#include "RuntimeRenderResourceCache.h"
#include "RuntimeTextureUpload.h"
#include "../Api/Internal/PreparedTextureLayout.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>

namespace GRuntime {
namespace {
// Limit transient copying per presented render, not the resident texture set.
constexpr std::uint64_t UploadBytesPerFrame=8u*1024u*1024u;
constexpr std::size_t MaxPredictedRequests=16;

bool PredictionFull(const RenderResourceCache& cache) {
    return cache.TextureRequests.size()+cache.TextureReading.has_value()+
        cache.TextureUploading.has_value()>=MaxPredictedRequests;
}

// One record at an admission, promotion, or publication, never per draw.
// Dynamic resource identities belong only in the opt-in CSV, not Tracy plots.
void TraceTexture(const char* action,const ResourceReference& reference,const TextureUploadSource* source=nullptr) {
#if defined(_WIN32)
    auto& stream=GameSproutFrameTiming::Runtime();
    if(!stream)return;
    char label[192];
    std::snprintf(label,sizeof(label),"render/texture/%s/%s/%.96s_%llu",
        !source?"cache":source->ArtifactBytes?"resident":"file",action,reference.Guid.c_str(),
        static_cast<unsigned long long>(reference.LocalID));
    for(char* p=label;*p;++p)if(*p==','||*p=='\n'||*p=='\r')*p='_';
    GameSproutFrameTiming::Count(stream,label,source?source->ArtifactSize:1);
#else
    (void)action;(void)reference;(void)source;
#endif
}

bool ValidSource(TextureUploadSource& source) {
    if(source.ArtifactPath.empty()!=bool(source.ArtifactBytes))return false;
    if(source.ArtifactBytes&&source.ArtifactBytes->size()!=source.ArtifactSize)return false;
    if(!PreparedTextureLayout::Validate(source,source.ArtifactSize))return false;
    const auto& last=source.Subresources.back();
    return last.Offset+std::uint64_t(last.RowPitch)*last.Height==source.ArtifactSize;
}
}

void RenderResourceCache::PruneTextureRequests(bool cancel) {
    const auto stale=[&](const TextureRequest& request) {
        return cancel||Textures.contains(Renderer::ResourceKey(request.Reference))||
            request.Revision!=Provider.GetResourceRevision(request.Reference);
    };
    bool dropped=std::erase_if(TextureRequests,stale)!=0;
    if(TextureUploading&&stale(TextureUploading->Request)) {
        TextureUploading.reset();
        dropped=true;
    }
    if(!dropped&&!(cancel&&RetryMaterialPredictions))return;
    for(auto& [key,material]:Materials) {
        material.TexturePrefetchConsidered=false;
        if(cancel)material.TexturePredictionDeferred=false;
    }
    if(cancel)RetryMaterialPredictions=false;
    ++TexturePrefetchRevision;
}

// One upload owns its unpublished GPU target. A resident lease can be
// consumed immediately on demand, including the tail of a predicted upload.
// A failed prediction never installs a failed or partial texture in Textures.
bool RenderResourceCache::AdvanceTexture(Renderer& view,TextureReadResult& upload,bool required) {
    const auto& request=upload.Request;
    const auto& source=request.Source;
    const auto* pixels=source.ArtifactBytes?source.ArtifactBytes->data():upload.Pixels.data();
    const auto size=source.ArtifactBytes?source.ArtifactBytes->size():upload.Pixels.size();
    const auto fail=[&](const std::string& reason) {
        upload.Target.reset();
        upload.Subresource=0;upload.Row=0;
        TraceTexture("failed",request.Reference,&source);
        TexturePrefetchFailures.insert_or_assign(Renderer::ResourceKey(request.Reference),request.Revision);
        if(required)view.Diagnostic("Texture "+request.Reference.Guid+"_"+
            std::to_string(request.Reference.LocalID)+": "+reason);
        return true;
    };
    try {
        if(!upload.Target)upload.Target.reset(Device.CreateTexture(PreparedTextureDescription(source)));
        if(!upload.Target)return fail(view.DeviceError("Allocate prefetched texture"));
        const auto budget=required?std::numeric_limits<std::uint64_t>::max():UploadBytesPerFrame;
        TextureUploadProgress progress{upload.Subresource,upload.Row};
        const auto result=UploadPreparedRows(Device,upload.Target.get(),source.Subresources,{pixels,size},progress,budget);
        if(result==TextureUploadResult::Invalid)return fail("Invalid prefetched texture row range");
        if(result==TextureUploadResult::Failed)return fail(view.DeviceError("Upload prefetched texture"));
        upload.Subresource=progress.Subresource;upload.Row=progress.Row;
        if(!required)view._Statistics.PrefetchUploadBytes+=progress.Bytes;
        if(result==TextureUploadResult::Pending)return false;
        std::unique_ptr<GRHI::ISampler> sampler(view.CreateTextureSampler(source.Sampler));
        if(!sampler)return fail(view.DeviceError("Create prefetched texture sampler"));
        auto [it,inserted]=Textures.try_emplace(Renderer::ResourceKey(request.Reference));
        if(!inserted)return true;
        auto& entry=it->second;
        entry.ResourceRevision=request.Revision;
        entry.SRGB=source.SRGB;
        entry.Texture=upload.Target.release();
        entry.Sampler=sampler.release();
        TraceTexture(required?"required":"prefetched",request.Reference,&source);
        if(!required)++view._Statistics.PrefetchedTextures;
        return true;
    } catch(const std::exception& e) {return fail(e.what());}
    catch(...) {return fail("Unexpected texture upload failure");}
}

bool Renderer::PrefetchTexture(const ResourceReference& reference,bool visible) {
    if(reference.Guid.empty()||!reference.LocalID)return false;
    auto& cache=_ResourceCache;
    const ResourceKey key(reference);
    if(_Textures.contains(key)) {
        if(visible)TraceTexture("hit",reference);
        return false;
    }
    const auto obtain=[&](RenderResourceCache::TextureRequest&& request) {
        if(visible&&request.Source.ArtifactBytes) {
            GAMESPROUT_FRAME_SCOPE(Runtime,"render/upload_resident_texture");
            RenderResourceCache::TextureReadResult upload{std::move(request)};
            cache.AdvanceTexture(*this,upload,true);
            return false;
        }
        cache.TextureRequests.push_back(std::move(request));
        return true;
    };
    if(cache.TextureUploading&&cache.TextureUploading->Request.Reference==reference) {
        if(!visible||!cache.TextureUploading->Request.Source.ArtifactBytes)return true;
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/finish_resident_texture");
        TraceTexture("partial_hit",reference,&cache.TextureUploading->Request.Source);
        cache.AdvanceTexture(*this,*cache.TextureUploading,true);
        cache.TextureUploading.reset();
        return false;
    }
    if(cache.TextureReading&&cache.TextureReading->Reference==reference&&
       cache.TextureReading->Revision==_Resources.GetResourceRevision(reference))return true;
    const auto queued=std::find_if(cache.TextureRequests.begin(),cache.TextureRequests.end(),
        [&](const auto& request){return request.Reference==reference;});
    if(queued!=cache.TextureRequests.end()) {
        if(visible&&queued->Source.ArtifactBytes) {
            TraceTexture("queued_hit",reference,&queued->Source);
            auto request=std::move(*queued);
            cache.TextureRequests.erase(queued);
            return obtain(std::move(request));
        }
        queued->Visible|=visible;
        return true;
    }
    if(!visible&&PredictionFull(cache))return false;
    const auto revision=_Resources.GetResourceRevision(reference);
    const auto failed=cache.TexturePrefetchFailures.find(key);
    if(failed!=cache.TexturePrefetchFailures.end()&&failed->second==revision)return false;
    TextureUploadSource source;
    try {
        // The extension owns both file and resident resolution. A miss or
        // exception goes straight to the ordinary path, never a second query.
        if(auto* provider=dynamic_cast<ITextureUploadSourceProvider*>(&_Resources)) {
            if(!provider->ResolveTextureUploadSource(reference,source))return false;
        } else if(!_Resources.ResolveTexturePrefetch(reference,source))return false;
    } catch(const std::exception& e) {
        if(visible)Diagnostic("Resolve texture prefetch "+reference.Guid+": "+e.what());
        return false;
    } catch(...) {
        if(visible)Diagnostic("Resolve texture prefetch failed for "+reference.Guid);
        return false;
    }
    if(!ValidSource(source)) {
        if(visible)Diagnostic("Invalid texture prefetch source for "+reference.Guid+"_"+std::to_string(reference.LocalID));
        return false;
    }
    // Uploading less than a complete row is unsupported. Leave oversized
    // rows to the normal required path instead of exceeding the frame budget.
    if((!visible||!source.ArtifactBytes)&&std::any_of(source.Subresources.begin(),source.Subresources.end(),
        [](const auto& sub){return sub.RowPitch>UploadBytesPerFrame;}))return false;
    TraceTexture(visible?"visible_miss":"predict",reference,&source);
    return obtain({reference,revision,std::move(source),visible});
}

void Renderer::PredictMaterialTextures(Material& material) {
    if(material.TexturePrefetchConsidered||material.TexturePredictionDeferred||!_TexturePrefetchEnabled)return;
    if(PredictionFull(_ResourceCache)) {
        material.TexturePredictionDeferred=_ResourceCache.RetryMaterialPredictions=true;
        return;
    }
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/predict_material_textures");
    PrefetchTexture(material.Data.BaseColorTexture,false);
    PrefetchTexture(material.Data.NormalTexture,false);
    for(const auto& binding:material.Data.Textures)PrefetchTexture(binding.Texture,false);
    material.TexturePrefetchConsidered=!PredictionFull(_ResourceCache);
    if(!material.TexturePrefetchConsidered)
        material.TexturePredictionDeferred=_ResourceCache.RetryMaterialPredictions=true;
}

bool Renderer::ShadowMasksInFlight() const {
    if(!_TexturePrefetchEnabled)return false;
    const auto& cache=_ResourceCache;
    // Publication in a sibling viewport, failure, cancellation, or a new
    // revision must all make the next shadow pass resolve the material again.
    // Inspect active requests without requeuing or synchronously loading any.
    for(const auto& mask:_PendingShadowMasks) {
        const ResourceKey key(mask);
        if(_Textures.contains(key)||cache.TexturePrefetchFailures.contains(key))return false;
        const auto revision=_Resources.GetResourceRevision(mask);
        const auto same=[&](const auto& request) {
            return request.Reference==mask&&request.Revision==revision&&!request.Source.ArtifactBytes;
        };
        if(cache.TextureReading&&same(*cache.TextureReading))continue;
        if(cache.TextureUploading&&same(cache.TextureUploading->Request))continue;
        if(!std::any_of(cache.TextureRequests.begin(),cache.TextureRequests.end(),same))return false;
    }
    return true;
}

void Renderer::BeginTexturePrefetchFrame(bool enabled) {
    auto& cache=_ResourceCache;
    if(_TexturePrefetchEnabled!=enabled)_PreparedKnown=false;
    _TexturePrefetchEnabled=enabled;
    if(_HasPrefetchLease!=enabled) {
        _HasPrefetchLease=enabled;
        if(enabled)++cache.PrefetchViews;
        else {
            if(!--cache.PrefetchViews)cache.PruneTextureRequests(true);
        }
    }
    if(!enabled)return;
    const auto current=[&](const auto& request) {
        return !_Textures.contains(ResourceKey(request.Reference))&&
            request.Revision==_Resources.GetResourceRevision(request.Reference);
    };
    if(cache.TextureUploading&&!current(cache.TextureUploading->Request)) {
        cache.TextureUploading.reset();
        ++cache.TexturePrefetchRevision;
    }
    if(!cache.TextureUploading&&cache.TextureRead.valid()&&
       cache.TextureRead.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
        auto result=cache.TextureRead.get();
        cache.TextureReading.reset();
        if(!current(result.Request))++cache.TexturePrefetchRevision;
        else if(result.Pixels.empty()) {
            // Retry through the normal provider when visible. The provider
            // owns error reporting and tracks failed artifacts for recovery.
            cache.TexturePrefetchFailures.insert_or_assign(ResourceKey(result.Request.Reference),result.Request.Revision);
            ++cache.TexturePrefetchRevision;
        } else cache.TextureUploading=std::move(result);
    }
    if(cache.TextureUploading) {
        GAMESPROUT_FRAME_SCOPE(Runtime,"render/upload_predicted_texture");
        if(cache.AdvanceTexture(*this,*cache.TextureUploading,false)) {
            // Only file-backed draws can contain pending bindings. Resident
            // predictions never reach a visible packet before publication.
            if(!cache.TextureUploading->Request.Source.ArtifactBytes)++cache.TexturePrefetchRevision;
            cache.TextureUploading.reset();
        }
    }
    if(_SeenTexturePrefetchRevision!=cache.TexturePrefetchRevision) {
        _SeenTexturePrefetchRevision=cache.TexturePrefetchRevision;
        _PreparedKnown=false;
    }
}

void Renderer::EndTexturePrefetchFrame() {
    if(!_TexturePrefetchEnabled)return;
    auto& cache=_ResourceCache;
    while(!cache.TextureRead.valid()&&!cache.TextureRequests.empty()) {
        auto next=std::find_if(cache.TextureRequests.begin(),cache.TextureRequests.end(),
            [](const auto& request){return request.Visible;});
        if(next==cache.TextureRequests.end())next=cache.TextureRequests.begin();
        if(next->Source.ArtifactBytes&&cache.TextureUploading)break;
        auto request=std::move(*next);
        cache.TextureRequests.erase(next);
        if(_Textures.contains(ResourceKey(request.Reference))||
           request.Revision!=_Resources.GetResourceRevision(request.Reference)) {
            _PreparedKnown=false;
            continue;
        }
        if(request.Source.ArtifactBytes) {
            cache.TextureUploading.emplace(RenderResourceCache::TextureReadResult{std::move(request)});
            break;
        }
        const auto read=[request]() mutable {
            RenderResourceCache::TextureReadResult result{std::move(request),{}};
            const auto& source=result.Request.Source;
            try {
                const std::filesystem::path path(std::u8string(source.ArtifactPath.begin(),source.ArtifactPath.end()));
                const auto& last=source.Subresources.back();
                const auto bytes=last.Offset+std::uint64_t(last.RowPitch)*last.Height;
                if(!path.is_absolute()||bytes>std::uint64_t(std::numeric_limits<std::streamsize>::max())||
                   bytes>std::numeric_limits<std::size_t>::max()||
                   source.ArtifactSize>std::uint64_t(std::numeric_limits<std::streamoff>::max()))return result;
                std::ifstream file(path,std::ios::binary|std::ios::ate);
                if(!file||file.tellg()!=static_cast<std::streamoff>(source.ArtifactSize))return result;
                result.Pixels.resize(static_cast<std::size_t>(bytes));
                if(!file.seekg(0)||!file.read(reinterpret_cast<char*>(result.Pixels.data()),
                    static_cast<std::streamsize>(result.Pixels.size())))result.Pixels={};
            } catch(...) {result.Pixels={};}
            return result;
        };
        try {
            cache.TextureRead=std::async(std::launch::async,read);
            cache.TextureReading=std::move(request);
        } catch(...) {
            cache.TexturePrefetchFailures.insert_or_assign(ResourceKey(request.Reference),request.Revision);
            _PreparedKnown=false;
        }
    }
    // The object that requested a texture may now be outside an entire
    // skipped cell, or its prepared list may be unchanged. Resume the actual
    // material when a slot opens without rebuilding either draw list.
    if(cache.RetryMaterialPredictions&&!PredictionFull(cache)) {
        cache.RetryMaterialPredictions=false;
        for(auto& [key,material]:cache.Materials) {
            if(!material.TexturePredictionDeferred)continue;
            material.TexturePredictionDeferred=false;
            PredictMaterialTextures(material);
            if(PredictionFull(cache))break;
        }
    }
    _Statistics.TexturePrefetchPending=cache.TextureRead.valid()||cache.TextureUploading.has_value()||
        !cache.TextureRequests.empty()||cache.RetryMaterialPredictions||!_PreparedKnown;
}
}
