#include "RendererAppearance.h"
#include "Api/RuntimeBuiltinResources.h"
#include "Api/RuntimeMaterialOverrides.h"
#include "GRuntime.h"
#include <atomic>
#include <set>
#include <tuple>
#include <utility>

namespace GRuntime {
namespace {
std::uint64_t NewLayout() {
    static std::atomic<std::uint64_t> generation{0};
    return ++generation;
}
std::string Identity(const ResourceReference& resource) {
    return resource.Guid+"/"+std::to_string(resource.LocalID);
}
bool Finite(Vector3 v) {
    return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
}
template<typename Map> void Prune(Map& entries) {
    if (entries.size()>=128 && entries.size()%64==0)
        std::erase_if(entries,[](const auto& item){return item.second.expired();});
}
bool ValidChannels(const MeshRenderData& mesh, std::vector<MorphChannelInfo>& result, std::string& error) {
    std::set<MorphChannelID> ids;
    for (const auto& c : mesh.MorphChannels) {
        auto fail = [&] { error="Invalid morph channel "+std::to_string(c.ID)+" ("+c.Name+")"; return false; };
        if (!c.ID || !ids.insert(c.ID).second || c.Name.empty() || c.Name.find('\0')!=c.Name.npos ||
            !IsValidMorphEvaluation(c)) return fail();
        MorphChannelInfo info{c.ID,c.Name,c.MinWeight,c.MaxWeight,c.DefaultWeight,{},c.Mode};
        for (const auto& target : c.Targets) {
            info.Targets.push_back(target.Weight);
            std::uint32_t next=0;
            for (const auto& d : target.Deltas) {
                if (d.Vertex>=mesh.VertexCount || d.Vertex<next ||
                    !Finite(d.Position) || !Finite(d.Normal) || !Finite(d.Tangent)) return fail();
                next=d.Vertex+1;
            }
        }
        result.push_back(std::move(info));
    }
    return true;
}
bool SameEntry(const MaterialOverride& a, const MaterialOverride& b) {
    return a.Slot==b.Slot && a.Name==b.Name && SameMaterialValue(a.Value,b.Value);
}
auto KeyOf(const MaterialOverride& entry) { return std::tie(entry.Slot,entry.Name); }
}

AppearanceResources& Runtime::AppearanceCache() {
    if (!_AppearanceCache || _AppearanceCache->Provider!=GetResourceProvider()) {
        auto cache=std::make_shared<AppearanceResources>();
        cache->Provider=GetResourceProvider();
        cache->Generation=NewLayout();
        _AppearanceCache=std::move(cache);
    }
    return *_AppearanceCache;
}
std::shared_ptr<const MeshLayout> AppearanceResources::GetMesh(const ResourceReference& ref,std::string& error) {
    const Key key{ref.Guid,ref.LocalID};
    const bool builtin=GetBuiltinMeshName(ref)!=nullptr;
    if (ref.Guid.empty() || (!Provider && !builtin)) { error="Missing mesh or resource provider: "+Identity(ref);return {}; }
    const auto revision=builtin?0:Provider->GetResourceRevision(ref);
    if (auto found=Meshes.find(key);found!=Meshes.end())
        if (auto cached=found->second.lock();cached && cached->Version==revision) return cached;
    auto layout=std::make_shared<MeshLayout>();
    layout->Resource=ref;
    layout->Version=revision;
    if (!builtin) {
        MeshRenderData data;
        if (!Provider->LoadMesh(ref,data,error) || !ValidChannels(data,layout->Channels,error)) {
            error="Mesh "+Identity(ref)+": "+error;
            return {};
        }
        layout->Bones=std::move(data.Bones);
        layout->HasTangents=data.TangentOffset>=0;
        for (const auto& section : data.Sections) {
            if (section.MaterialSlot>=1024) {error="Invalid material slot in mesh "+Identity(ref);return {};}
            layout->MaterialSlots=std::max(layout->MaterialSlots,section.MaterialSlot+1);
        }
        if (Provider->GetResourceRevision(ref)!=revision) {error="Mesh changed during load: "+Identity(ref);return {};}
    }
    Prune(Meshes);
    Meshes[key]=layout;
    return layout;
}
std::shared_ptr<const MaterialLayout> AppearanceResources::GetMaterial(const ResourceReference& ref,std::string& error) {
    const Key key{ref.Guid,ref.LocalID};
    if (!Provider && !ref.Guid.empty()) { error="Missing material provider: "+Identity(ref);return {}; }
    const auto version=ref.Guid.empty()?0:Provider->GetResourceRevision(ref);
    if (const auto it=Materials.find(key);it!=Materials.end()) {
        if (auto cached=it->second.lock();cached && cached->Version==version &&
            (cached->Material.Shader.Guid.empty() || Provider->GetResourceRevision(cached->Material.Shader)==cached->ShaderVersion))
            return cached;
    }
    auto layout=std::make_shared<MaterialLayout>();
    layout->Resource=ref;
    layout->Version=version;
    if (!ref.Guid.empty() && !Provider->LoadMaterial(ref,layout->Material,error)) {
        error="Material "+Identity(ref)+": "+error;
        return {};
    }
    const auto& shader=layout->Material.Shader;
    if (!shader.Guid.empty()) {
        layout->ShaderVersion=Provider->GetResourceRevision(shader);
        ShaderRenderData data;
        if (!Provider->LoadShader(shader,data,error) || data.Passes.empty()) {
            error="Shader "+Identity(shader)+": "+error;
            return {};
        }
        for (const auto& pass : data.Passes) {
            layout->NeedsTangent|=pass.Vertex.UsesTangent;
            for (const auto* stage : {&pass.Vertex,&pass.Fragment}) {
                for (const auto& block : stage->Uniforms) {
                    if (block.Source!=ShaderUniformSource::Material) continue;
                    for (const auto& field : block.Members) {
                        if (field.IsColor && field.Type!=ShaderValueType::Float4) {error="Invalid color field "+field.Name;return {};}
                        const auto& properties=layout->Material.Properties;
                        const auto property=std::find_if(properties.begin(),properties.end(),
                            [&](const auto& p){return p.Name==field.Name;});
                        if (property!=properties.end() && (property->Type!=field.Type || property->IsColor!=field.IsColor)) {
                            error="Mismatched material and shader field "+field.Name+" in "+Identity(ref);
                            return {};
                        }
                        layout->Members.push_back(field);
                    }
                }
                for (const auto& texture : stage->Textures) layout->Textures.push_back(texture.Name);
            }
        }
    }
    Prune(Materials);
    if ((!ref.Guid.empty() && Provider->GetResourceRevision(ref)!=version) ||
        (!shader.Guid.empty() && Provider->GetResourceRevision(shader)!=layout->ShaderVersion)) {
        error="Material or shader changed during load: "+Identity(ref);return {};
    }
    Materials[key]=layout;
    return layout;
}

const MorphChannelInfo* RendererAppearance::Channel(MorphChannelID id) const {
    if (Mesh) for (const auto& channel : Mesh->Channels) if (channel.ID==id) return &channel;
    return nullptr;
}
bool RendererAppearance::CheckWeights(std::span<const MorphWeight> values) {
    for (auto it=values.begin();it!=values.end();++it) {
        if (!std::isfinite(it->Value) || !Channel(it->ID) ||
            std::any_of(values.begin(),it,[&](const auto& prior){return prior.ID==it->ID;})) {
            Error="Invalid, missing or duplicate morph channel "+std::to_string(it->ID);
            return false;
        }
    }
    return true;
}
bool RendererAppearance::CheckDriverChannels(std::string& error) const {
    const auto check=[&](MorphChannelID id) {
        if (Channel(id)) return true;
        error="Missing morph driver channel "+std::to_string(id);
        return false;
    };
    const auto input=[&](const MorphDriverInput& i) {
        return i.Source!=MorphDriverSource::Channel || check(i.ID);
    };
    for (const auto& d : Drivers->Drivers) {
        if (!check(d.Output) || !input(d.Input)) return false;
        for (const auto& step : d.Steps) if (!input(step.Input)) return false;
    }
    return true;
}
void RendererAppearance::ClearDrivers() {
    Drivers.reset();
    DriverParameters.clear();
    DriverCorrections.clear();
    DriverScratch.clear();
}
void RendererAppearance::InvalidateMesh() {
    Mesh.reset();
    Layout=0;
    Animation.clear();
    ClearDrivers();
    Base.clear();
    Live.clear();
    Defaults.Weights.clear();
}
bool RendererAppearance::MatchesMesh(const AppearanceResources& resources,const ResourceReference& ref) const {
    return Mesh && Generation==resources.Generation && Mesh->Resource==ref &&
        (GetBuiltinMeshName(ref) || (resources.Provider && resources.Provider->GetResourceRevision(ref)==Mesh->Version));
}
bool RendererAppearance::BindMesh(AppearanceResources& resources,const ResourceReference& ref,bool preserve) {
    if (MatchesMesh(resources,ref)) return true;
    auto replacement=resources.GetMesh(ref,Error);
    if (!replacement) return false;
    if (!preserve) InvalidateMesh();
    auto old=std::exchange(Mesh,std::move(replacement));
    if (!CheckWeights(Defaults.Weights) || !CheckWeights(Base) || !CheckWeights(Live) ||
        (Drivers && !CheckDriverChannels(Error))) {
        Mesh=std::move(old);
        return false;
    }
    for (const auto& entry : Animation) if (!Channel(entry.Operation.Channel)) {
        Mesh=std::move(old);
        Error="Missing animated morph channel "+std::to_string(entry.Operation.Channel);
        return false;
    }
    Generation=resources.Generation;
    Layout=NewLayout();
    return true;
}

bool RendererAppearance::CheckMaterials(AppearanceResources& resources,std::span<const ResourceReference> slots,
                                        std::span<const MaterialOverride> values) {
    using Key=std::pair<std::uint32_t,std::string_view>;
    std::set<Key> seen;
    for (const auto& entry : values) {
        const auto reject=[&](const std::string& cause) {
            Error="Material slot "+std::to_string(entry.Slot)+"."+entry.Name+": "+cause;
            return false;
        };
        if (entry.Slot>=slots.size() || !seen.emplace(entry.Slot,entry.Name).second)
            return reject("missing slot or duplicate property");
        auto layout=resources.GetMaterial(slots[entry.Slot],Error);
        if (!layout) return false;
        const auto* texture=std::get_if<ResourceReference>(&entry.Value);
        if (!layout->Material.Shader.Guid.empty()) {
            if (texture) {
                if (std::find(layout->Textures.begin(),layout->Textures.end(),entry.Name)==layout->Textures.end())
                    return reject("texture not declared by the shader");
            } else {
                bool found=false;
                for (const auto& member : layout->Members) if (member.Name==entry.Name) {
                    if (member.IsColor!=std::holds_alternative<Color>(entry.Value)) return reject("color/vector mismatch");
                    found=true;
                }
                if (!found) return reject("not a reflected material property");
            }
        }
        auto material=layout->Material;
        if (!MaterialOverrides::Assign(material,entry)) return reject("unknown property, invalid value or type mismatch");
        if (texture) {
            if (!resources.Provider) return reject("missing texture provider");
            const auto version=resources.Provider->GetResourceRevision(*texture);
            auto it=std::find_if(Textures.begin(),Textures.end(),[&](const auto& t){return t.Resource==*texture;});
            if (it==Textures.end() || it->ProviderGeneration!=resources.Generation || it->Revision!=version) {
                TextureRenderData data;
                if (!resources.Provider->LoadTexture(*texture,data,Error) || data.Dimension!=TextureDimension::Texture2D ||
                    resources.Provider->GetResourceRevision(*texture)!=version)
                    return reject("invalid 2D texture "+Identity(*texture)+" "+Error);
                BoundTexture value{*texture,resources.Generation,version,data.SRGB};
                if (it==Textures.end()) {Textures.push_back(std::move(value));it=std::prev(Textures.end());}
                else *it=std::move(value);
            }
            if (it->SRGB && layout->Material.Shader.Guid.empty() && entry.Name=="NormalTexture")
                return reject("a normal map must use linear sampling");
        }
        Slots[entry.Slot]=std::move(layout);
    }
    return true;
}
void RendererAppearance::PruneBindings() {
    const auto used=[&](const auto& predicate) {
        return std::any_of(Defaults.Materials.begin(),Defaults.Materials.end(),predicate) ||
            std::any_of(Overrides.begin(),Overrides.end(),predicate);
    };
    std::erase_if(Slots,[&](const auto& item){return !used([&](const auto& v){return v.Slot==item.first;});});
    std::erase_if(Textures,[&](const auto& item){return !used([&](const auto& v){
        const auto* texture=std::get_if<ResourceReference>(&v.Value);
        return texture && *texture==item.Resource;
    });});
}
double RendererAppearance::AnimatedWeight(const MorphChannelInfo& channel,float base) const {
    for (const auto& input : Animation) if (input.Operation.Channel==channel.ID)
        return input.Operation.BaseFactor*base+input.Operation.Offset;
    return base;
}
float RendererAppearance::Weight(const MorphChannelInfo& channel,MorphSource source) const {
    const auto lookup=[&](const auto& values,float fallback) {
        for (const auto& input : values) if (input.ID==channel.ID) return input.Value;
        return fallback;
    };
    const float base=lookup(Base,lookup(Defaults.Weights,channel.DefaultWeight));
    if (source==MorphSource::Base) return base;
    const float live=lookup(Live,0.0f);
    if (source==MorphSource::LiveDelta) return live;
    double result=AnimatedWeight(channel,base);
    if (Drivers) result+=lookup(DriverCorrections,0.0f);
    return static_cast<float>(std::clamp(result+live,double(channel.MinWeight),double(channel.MaxWeight)));
}
bool RendererAppearance::Compose() {
    Weights next;
    if (!Mesh) next=Defaults.Weights; // A document may be instantiated without a display device or mesh provider.
    if (Mesh) for (const auto& channel : Mesh->Channels) {
        const auto value=Weight(channel,MorphSource::Evaluated);
        if (value!=channel.DefaultWeight) next.push_back({channel.ID,value});
    }
    std::sort(next.begin(),next.end(),[](const auto& a,const auto& b){return a.ID<b.ID;});
    Values values=Defaults.Materials;
    for (const auto& entry : Overrides) {
        auto it=std::find_if(values.begin(),values.end(),[&](const auto& item){return KeyOf(item)==KeyOf(entry);});
        if (it==values.end()) values.push_back(entry);
        else *it=entry;
    }
    std::sort(values.begin(),values.end(),[](const auto& a,const auto& b){return KeyOf(a)<KeyOf(b);});
    if (next==Snapshot.Weights && std::equal(values.begin(),values.end(),Snapshot.Materials.begin(),Snapshot.Materials.end(),SameEntry))
        return false;
    Snapshot.Weights.swap(next);
    Snapshot.Materials.swap(values);
    ++Snapshot.Revision;
    return true;
}
}
