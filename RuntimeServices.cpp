#include "GRuntime.h"

namespace GRuntime {
bool Runtime::RegisterRuntimeService(std::string_view name,IRuntimeService* service) {
    if(!IsOwnerThread()||_ShuttingDown||name.empty()||!service)return false;
    return _RuntimeServices.try_emplace(std::string(name),service).second;
}
void Runtime::UnregisterRuntimeService(std::string_view name,IRuntimeService* service) {
    if(!IsOwnerThread()||!service)return;
    const auto entry=_RuntimeServices.find(name);
    if(entry!=_RuntimeServices.end()&&entry->second==service)_RuntimeServices.erase(entry);
}
IRuntimeService* Runtime::FindRuntimeService(std::string_view name) const {
    if(!IsOwnerThread()||_ShuttingDown)return nullptr;
    const auto entry=_RuntimeServices.find(name);
    return entry!=_RuntimeServices.end()?entry->second:nullptr;
}
}
