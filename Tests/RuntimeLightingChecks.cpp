#include "GRuntimeExport.h"
#include "SceneDocument.h"
#include "PrefabDocument.h"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
void Check(bool value,const std::string& message) {if(!value)throw std::runtime_error(message);}
class Listener final : public GRuntime::IRuntimeListener {
public:
    unsigned Changes=0;
    void OnSceneNodeEvent(const GRuntime::SceneNodeEvent& event) override {
        if(event.Type==GRuntime::SceneNodeEventType::ComponentChanged&&event.ComponentType=="GRuntime.Light")++Changes;
    }
};
}

int main(int argc,char** argv) {
    GRuntime::IGRuntime* runtime=nullptr;
    try {
        Check(argc==2,"Runtime directory required");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        auto* scene=runtime->CreateScene("Lighting");Check(scene,"Cannot create lighting scene");
        auto* object=scene->CreateGameObject("Sun");auto* light=object->AddComponent<GRuntime::ILightComponent>();
        Check(light&&light->GetSettings().Type==GRuntime::LightType::Directional&&light->IsEnabled()&&
            light->GetIntensity()==1&&light->GetCullingMask()==0xffffffffu&&!light->GetShadows().Enabled&&
            !light->GetShadows().CacheStaticCasters&&
            light->GetShadows().Resolution==2048&&light->GetShadows().CascadeCount==4&&
            light->GetShadows().DepthBias==.5f&&light->GetShadows().NormalBias==1,"Wrong default light contract");
        Check(object->AddComponent<GRuntime::ILightComponent>()==light,"Duplicate light was allocated");
        Check(!scene->AddComponent<GRuntime::ILightComponent>(),"Scene root accepted light component");
        const auto builtins=runtime->GetBuiltinComponentTypes();
        Check(std::any_of(builtins.begin(),builtins.end(),[](const auto& item){return item.TypeID=="GRuntime.Light";}),"Light missing in builtin catalog");
        runtime->ProcessPendingEvents();Listener listener;Check(runtime->RegisterListener(&listener),"Cannot register lighting listener");
        auto settings=light->GetSettings();settings.Color={2,0.5f,0.125f,1};settings.Intensity=3.5f;settings.CullingMask=0x80000001u;
        settings.Shadows.Enabled=true;settings.Shadows.Strength=.7f;settings.Shadows.Distance=70;
        settings.Shadows.Resolution=1024;settings.Shadows.CascadeCount=2;settings.Shadows.Soft=false;
        settings.Shadows.DepthBias=.25f;settings.Shadows.NormalBias=.75f;
        Check(light->SetSettings(settings),"Cannot set linear HDR light");runtime->ProcessPendingEvents();
        Check(listener.Changes==1,"Light change did not emit one component notification");
        Check(light->SetSettings(settings),"Unchanged settings rejected");runtime->ProcessPendingEvents();
        Check(listener.Changes==1,"Unchanged settings emitted an event");
        auto invalid=settings;invalid.Intensity=-1;invalid.Enabled=false;
        Check(!light->SetSettings(invalid)&&light->IsEnabled()&&light->GetIntensity()==3.5f,"Invalid settings partially changed light");
        invalid=settings;invalid.Color.G=std::numeric_limits<float>::quiet_NaN();
        Check(!light->SetSettings(invalid),"NaN color accepted");
        invalid=settings;invalid.Type=static_cast<GRuntime::LightType>(99);
        Check(!light->SetSettings(invalid),"Unsupported light type accepted");
        invalid=settings;invalid.Color.A=2;Check(!light->SetSettings(invalid),"Invalid alpha accepted");
        invalid=settings;invalid.Intensity=std::numeric_limits<float>::infinity();
        Check(!light->SetSettings(invalid),"Infinite intensity accepted");
        for(const auto& shadows:std::vector<GRuntime::LightShadowSettings>{
            [&]{auto value=settings.Shadows;value.Resolution=1000;return value;}(),
            [&]{auto value=settings.Shadows;value.CascadeCount=3;return value;}(),
            [&]{auto value=settings.Shadows;value.Distance=0;return value;}(),
            [&]{auto value=settings.Shadows;value.Strength=1.1f;return value;}(),
            [&]{auto value=settings.Shadows;value.DepthBias=-.1f;return value;}(),
            [&]{auto value=settings.Shadows;value.NormalBias=11;return value;}(),
            [&]{auto value=settings.Shadows;value.Distance=std::numeric_limits<float>::infinity();return value;}()}) {
            invalid=settings;invalid.Shadows=shadows;invalid.Enabled=false;
            Check(!light->SetSettings(invalid)&&light->IsEnabled()&&light->GetShadows()==settings.Shadows,"Invalid shadow settings partially changed light");
        }
        runtime->ProcessPendingEvents();Check(listener.Changes==1,"Rejected setting emitted events");
        settings.Shadows.CacheStaticCasters=true;
        Check(light->SetShadows(settings.Shadows)&&light->GetShadows().CacheStaticCasters,"Public API did not enable static shadow caching");
        runtime->ProcessPendingEvents();Check(listener.Changes==2,"Layering-only edit did not emit one component notification");
        runtime->UnregisterListener(&listener);

        SceneDocument::ObjectIDs identities;Json::Value document;std::string error;
        Check(SceneDocument::Serialize(*scene,identities,document,error),error);
        Json::Value& serializedLight=document["Objects"][0]["Components"][1];
        Check(serializedLight["Type"]=="GRuntime.Light"&&serializedLight["Settings"]["Type"]=="Directional"&&
            serializedLight["Settings"]["Color"][0].asFloat()==2&&serializedLight["Settings"]["CullingMask"].asUInt()==0x80000001u,
            "Document lost light color/mask");
        GRuntime::IScene* reopened=nullptr;SceneDocument::ObjectIDs reloadedIDs;
        Check(SceneDocument::Instantiate(document,*runtime,reopened,reloadedIDs,error),error);
        auto* reloaded=reopened->FindChild("Sun")->GetComponent<GRuntime::ILightComponent>();
        Check(reloaded&&reloaded->GetIntensity()==3.5f&&reloaded->GetColor().R==2&&reloaded->GetCullingMask()==0x80000001u,
            "Scene reload lost light values");
        Check(reloaded->GetShadows()==settings.Shadows,"Scene reload lost cascade/shadow settings");
        Json::Value again;Check(SceneDocument::Serialize(*reopened,reloadedIDs,again,error)&&again==document,"Light scene was not stable after reload");
        auto bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Unexpected"]=10;
        Check(!SceneDocument::Validate(bad,error)&&error.find("Unexpected")!=std::string::npos,"Unknown light field was accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Type"]="Area";
        Check(!SceneDocument::Validate(bad,error),"Unsupported document light type accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["CullingMask"]=Json::UInt64(0x100000000ull);
        Check(!SceneDocument::Validate(bad,error),"Oversized light mask accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Intensity"]=-1;
        Check(!SceneDocument::Validate(bad,error),"Negative document intensity accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Shadows"]["Resolution"]=8192;
        Check(!SceneDocument::Validate(bad,error),"Unsupported shadow resolution accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Shadows"]["Enabled"]=1;
        Check(!SceneDocument::Validate(bad,error),"Numeric shadow enabled accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Shadows"]["CacheStaticCasters"]=1;
        Check(!SceneDocument::Validate(bad,error)&&error.find("CacheStaticCasters")!=std::string::npos,"Numeric static shadow caching accepted");
        bad=document;bad["Objects"][0]["Components"][1]["Settings"]["Shadows"]["Unexpected"]=true;
        Check(!SceneDocument::Validate(bad,error)&&error.find("Unexpected")!=std::string::npos,"Unknown shadow field accepted");

        auto defaultShadows=document;
        defaultShadows["Objects"][0]["Components"][1]["Settings"]["Shadows"].removeMember("CacheStaticCasters");
        GRuntime::IScene* defaultScene=nullptr;SceneDocument::ObjectIDs defaultIDs;
        Check(SceneDocument::Instantiate(defaultShadows,*runtime,defaultScene,defaultIDs,error),error);
        auto* defaultLight=defaultScene->FindChild("Sun")->GetComponent<GRuntime::ILightComponent>();
        Check(defaultLight&&defaultLight->GetShadows().Enabled&&!defaultLight->GetShadows().CacheStaticCasters,"Omitted caching setting changed the default shadow policy");
        Check(runtime->DestroyScene(defaultScene),"Cannot destroy default shadow fixture");

        // Prefab has the same object-document component contract, with fresh
        // live identities for each instance and stable authored component IDs.
        auto prefabDocument=document;prefabDocument.removeMember("RootComponents");
        prefabDocument.removeMember("EnvironmentLighting");
        std::vector<std::uint8_t> bytes;Check(PrefabDocument::Encode(prefabDocument,bytes,error),error);
        Json::Value decoded;Check(PrefabDocument::Decode(bytes,decoded,error)&&decoded==prefabDocument,error);
        GRuntime::PrefabData prefab;prefab.Bytes=bytes;
        std::vector<GRuntime::PrefabObjectMapping> mappings;
        auto* instance=runtime->InstantiatePrefabData(scene,prefab,nullptr,mappings,error);Check(instance,error);
        auto* instanceLight=instance->GetComponent<GRuntime::ILightComponent>();
        Check(instanceLight&&instanceLight!=light&&instanceLight->GetIntensity()==3.5f&&instanceLight->GetColor().R==2,
            "Prefab did not instantiate independent light settings");
        Check(instanceLight->GetShadows()==settings.Shadows,"Prefab lost shadow settings");
        auto patch=SceneDocument::SerializeComponent(*instanceLight,{});patch["Settings"]["Enabled"]=false;
        Check(SceneDocument::RestoreComponent(patch,*instance,*runtime,error)&&!instanceLight->IsEnabled(),error);
        Check(light->IsEnabled(),"Instance override changed source light");
        auto before=SceneDocument::SerializeComponent(*instanceLight,{});patch["Settings"]["Intensity"]=-2;
        Check(!SceneDocument::RestoreComponent(patch,*instance,*runtime,error)&&SceneDocument::SerializeComponent(*instanceLight,{})==before,
            "Rejected light override was not atomic");
        using GRuntime::LightType;
        Check(light->SetLightType(LightType::Point)&&light->SetRange(22)&&light->GetRange()==22,
            "Point light API failed");
        Check(light->SetLightType(LightType::Spot)&&light->SetSpotAngles(22,44),"Spot light API failed");
        auto spotShadow=light->GetShadows();spotShadow.NearPlane=.5f;spotShadow.Priority=230;
        Check(light->SetShadows(spotShadow)&&!light->SetRange(.25f)&&!light->SetSpotAngles(60,20),"Spot shadow/cone validation failed");
        const auto localDocument=SceneDocument::SerializeComponent(*light,{});
        Check(localDocument["Settings"]["Type"]=="Spot"&&localDocument["Settings"]["Range"].asFloat()==22&&
            localDocument["Settings"]["OuterSpotAngleDegrees"].asFloat()==44&&
            SceneDocument::RestoreComponent(localDocument,*instance,*runtime,error)&&instanceLight->GetShadows()==spotShadow&&
            instanceLight->GetSettings().InnerSpotAngleDegrees==22,"Spot light component did not round-trip");
        Check(runtime->DestroyScene(reopened)&&runtime->DestroyScene(scene),"Cannot release lighting scenes");
        delete runtime;std::cout<<"PASS Light API validation/events and Scene/Prefab persistence\n";return 0;
    } catch(const std::exception& error) {std::cerr<<"FAIL "<<error.what()<<'\n';delete runtime;return 1;}
}
