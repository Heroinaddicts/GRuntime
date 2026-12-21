#include "Internal/RuntimeScriptBindings.h"
#include <memory>

namespace {
using namespace GRuntime;
class Sender final : public ScriptBehaviour {
public:
    explicit Sender(IGRuntime*) {}
};
const bool Registered=Internal::RegisterScriptClass<Sender>(
    "a1111111111111111111111111111111","Sender",__FILE__,{"a1111111111111111111111111111111",1});
}
GAMESPROUT_GAME_MODULE()
extern "C" GAMESPROUT_SCRIPT_EXPORT bool PostFromFixture(GRuntime::IGRuntime* world,
    const GRuntime::IScript* target,int* state) {
    using namespace GRuntime;
    auto* dispatcher=dynamic_cast<IScriptDispatcher*>(world);
    std::string error;
    // Unregister must keep the operation barrier up while it destroys the
    // queued closure. Its deleter belongs to this module as well.
    auto token=std::shared_ptr<int>(state,[world](int* value){
        *value+=world->IsExecuting()?1:1000;
    });
    return dispatcher&&dispatcher->PostScript(target,[token](IScript&){*token+=100;},error);
}
