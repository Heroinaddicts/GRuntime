#include "RuntimeRenderResourceCache.h"
#include "GRuntime.h"
#include "../../Tools/FrameTiming.h"
#include <algorithm>
#include <exception>
#include <set>

namespace GRuntime {
bool Runtime::RequestRenderPreload(std::span<const RenderPreloadItem> items,std::string& error) {
    error.clear();
    if(!IsOwnerThread()||IsShuttingDown()) {
        error="Render preload requires a live Runtime on its owner thread";return false;
    }
    auto* provider=GetResourceProvider();
    if(!provider){error="Render preload requires an attached resource provider";return false;}
    const auto found=_RenderResourceCaches.find(provider);
    if(found==_RenderResourceCaches.end()||!found->second->Leases) {
        error="Render preload requires a live viewport for the attached resource provider";return false;
    }
    try {return RenderPreloadQueue::Enqueue(found->second->Preloads,items,error);}
    catch(const std::exception& e){error=e.what();}
    catch(...){error="Cannot queue render preload";}
    return false;
}

void Runtime::CancelRenderPreloads() {
    if(const auto found=_RenderResourceCaches.find(GetResourceProvider());found!=_RenderResourceCaches.end())
        found->second->Preloads.reset();
}

// Promote only the requested texture. Complete an already started upload from
// its current row, even for a file prediction. A file read already in flight
// only owns bytes and does not call back into the device or the provider.
Renderer::TextureGPU* Renderer::PreloadTexture(const ResourceReference& reference,bool enablePrefetch) {
    auto& cache=_ResourceCache;
    const ResourceKey key(reference);
    if(_Textures.contains(key))return Texture(reference);
    const auto finish=[&](RenderResourceCache::TextureReadResult& upload) {
        if(upload.Request.Revision==_Resources.GetResourceRevision(reference)&&
            (upload.Request.Source.ArtifactBytes||!upload.Pixels.empty()))
            cache.AdvanceTexture(*this,upload,true);
    };
    if(cache.TextureUploading&&cache.TextureUploading->Request.Reference==reference) {
        auto upload=std::move(*cache.TextureUploading);
        cache.TextureUploading.reset();
        ++cache.TexturePrefetchRevision;
        finish(upload);
    } else if(cache.TextureReading&&cache.TextureReading->Reference==reference&&
              cache.TextureReading->Revision==_Resources.GetResourceRevision(reference)) {
        cache.TextureReading.reset();
        ++cache.TexturePrefetchRevision;
        auto upload=cache.TextureRead.get();
        finish(upload);
    } else {
        const auto queued=std::find_if(cache.TextureRequests.begin(),cache.TextureRequests.end(),
            [&](const auto& request){return request.Reference==reference;});
        if(queued!=cache.TextureRequests.end()) {
            RenderResourceCache::TextureReadResult upload{std::move(*queued)};
            cache.TextureRequests.erase(queued);
            ++cache.TexturePrefetchRevision;
            finish(upload);
        } else if(enablePrefetch) {
            // Let the existing validator and uploader consume a resident
            // artifact. File sources use synchronous LoadTexture below.
            PrefetchTexture(reference,true);
            if(!cache.TextureRequests.empty()&&cache.TextureRequests.back().Reference==reference)
                cache.TextureRequests.pop_back();
        }
    }
    return Texture(reference);
}

void Renderer::PrepareRenderPreloads(bool enablePrefetch) {
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/preload_resources");
    // A request made by a provider during this batch belongs to the next
    // scene frame. Closing the last lease also destroys its pending queue.
    const auto batch=std::move(_ResourceCache.Preloads);
    std::size_t failures=0,meshUploads=0,lodUploads=0,textureUploads=0,materials=0,shaders=0;
    std::set<ResourceKey> failedTextures,failedShaders;
    // The ordinary path deliberately caches failures by revision. Never
    // publish a new negative entry on behalf of an optional request. Existing
    // entries may already be borrowed by a sibling viewport and stay intact.
    const auto texture=[&](const ResourceReference& ref,bool linear=false) {
        if(ref.Guid.empty()&&!ref.LocalID)return true;
        const ResourceKey key(ref);
        if(failedTextures.contains(key))return false;
        const bool cached=_Textures.contains(key);
        const bool rejected=_ResourceCache.TexturePrefetchFailures.contains(key);
        auto* ready=PreloadTexture(ref,enablePrefetch);
        if(!ready) {
            if(!cached)_Textures.erase(key);
            if(!rejected)_ResourceCache.TexturePrefetchFailures.erase(key);
            failedTextures.insert(key);
            return false;
        }
        if(!cached)++textureUploads;
        if(linear&&ready->SRGB) {
            Diagnostic("Lit map must be imported in Linear color space: "+ref.Guid+"_"+std::to_string(ref.LocalID));
            return false;
        }
        return true;
    };
    const auto material=[&](const ResourceReference& ref) {
        const ResourceKey key(ref);
        const bool cached=_Materials.contains(key);
        auto* value=MaterialData(ref);
        if(!value) {
            if(!cached)_Materials.erase(key);
            return false;
        }
        if(!cached)++materials;
        const auto& data=value->Data;
        if(data.Shader.Guid.empty()) {
            bool ok=texture(data.BaseColorTexture);
            if(data.ShadingModel==MaterialShadingModel::Lit) {
                ok&=texture(data.NormalTexture,true);
                ok&=texture(value->Surface.ORM,true);
                if(value->Surface.TransmissionStrength>0)ok&=texture(value->Surface.Transmission,true);
            }
            return ok;
        }
        const ResourceKey program(data.Shader);
        if(failedShaders.contains(program))return false;
        const bool known=_UserShaders.contains(program);
        auto* shader=Shader(data.Shader);
        if(!shader) {
            if(!known)_UserShaders.erase(program);
            failedShaders.insert(program);
            return false;
        }
        if(!known)++shaders;
        // Only the reflected samplers are dependencies. Pipeline variants
        // and custom vertex streams still require an actual draw pairing.
        bool ok=true;
        for(const auto& slot:shader->Data.Passes.front().Fragment.Textures) {
            const auto binding=std::find_if(data.Textures.begin(),data.Textures.end(),
                [&](const auto& entry){return entry.Name==slot.Name;});
            if(binding!=data.Textures.end())ok&=texture(binding->Texture);
            else {Diagnostic("Material texture property is missing: "+slot.Name);ok=false;}
        }
        return ok;
    };
    const auto mesh=[&](const ResourceReference& ref,bool vegetation) {
        const ResourceKey key(ref);
        const auto before=_Meshes.find(key);
        const bool cached=before!=_Meshes.end();
        const bool prepareLOD=vegetation&&(!cached||!before->second.VegetationLODChecked);
        auto* geometry=Mesh(ref,vegetation);
        if(!geometry) {
            if(!cached)_Meshes.erase(key);
            return false;
        }
        if(!cached)++meshUploads;
        if(prepareLOD) {
            for(const auto& level:geometry->VegetationLODs)if(level)++lodUploads;
            // Missing optional levels are normal for small/unsuitable meshes.
            // A reported upload or provider error must allow an on-demand retry.
            if(!_Error.empty()&&!geometry->VegetationLODs[0]) {
                geometry->VegetationLODChecked=false;
                return false;
            }
        }
        return true;
    };
    for(const auto& [key,vegetation]:batch->Items) {
        if(!batch->Requested(key))continue;
        // Isolate this item's diagnostics so even a full viewport error log
        // cannot hide a recoverable LOD preparation failure from the batch.
        std::string previous;
        previous.swap(_Error);
        bool ok=false;
        try {
            switch(key.Type) {
            case RenderPreloadKind::Mesh:ok=mesh(key.Resource,vegetation);break;
            case RenderPreloadKind::Material:ok=material(key.Resource);break;
            case RenderPreloadKind::Texture:ok=texture(key.Resource);break;
            default:break;
            }
        } catch(const std::exception& e){Diagnostic(e.what());}
        catch(...){Diagnostic("Unexpected render preload exception");}
        batch->Complete(key,ok);
        previous.swap(_Error);
        Diagnostic(previous);
        if(!ok) {
            ++failures;
            Diagnostic("Render preload failed for "+key.Resource.Guid+"_"+std::to_string(key.Resource.LocalID));
        }
    }
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_items",batch->Items.size());
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_failures",failures);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_mesh_uploads",meshUploads);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_lod_uploads",lodUploads);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_texture_uploads",textureUploads);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_material_loads",materials);
    GAMESPROUT_FRAME_COUNT(Runtime,"render/preload_shader_loads",shaders);
    // A provider may publish new revisions during synchronous preparation.
    // Recheck before extraction, while no frame-local bindings are borrowed.
    SyncRevision();
}
}
