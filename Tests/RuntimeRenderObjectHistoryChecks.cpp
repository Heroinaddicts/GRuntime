#include "../RenderObjectHistory.h"
#include <iostream>
#include <memory_resource>
#include <stdexcept>

namespace {
using namespace GRuntime;
using History=RenderObjectHistory<>;
using Kind=RenderObjectChangeKind;
using Changes=std::vector<RenderObjectChange>;
constexpr auto Base=History::BaseWindow;
constexpr auto Maximum=History::MaximumWindow;

void Check(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}

RenderObjectChange Event(std::uint64_t revision) {
    const Kind kinds[]{Kind::Transform,Kind::Mesh,Kind::Renderer,Kind::Layer};
    return {1+revision%113,revision,kinds[revision%4]};
}

void Write(auto& history,std::uint64_t& revision,std::size_t count) {
    for(std::size_t i=0;i<count;++i)history.Append(Event(++revision));
}

void Verify(const auto& history,std::uint64_t after,std::uint64_t revision) {
    Changes out;
    Check(history.Read(after,revision,out)&&out.size()==revision-after,"Lost a covered suffix");
    for(const auto& entry:out) {
        const auto expected=Event(++after);
        Check(entry.ObjectID==expected.ObjectID&&entry.Kind==expected.Kind&&entry.Revision==expected.Revision,
              "Changed event order, kind or identity");
    }
}

void CheckSmallUpdates() {
    History history;
    std::uint64_t revision=1;
    Changes out;
    for(unsigned i=0;i<4*Base;++i) {
        const auto previous=revision;
        Write(history,revision,2);
        Check(history.Read(previous,revision,out)&&out.size()==2,"Small incremental update lost");
        if(revision>Base+1)
            Check(!history.Read(revision-Base-1,revision,out),"A stale reader or cumulative writes grew the window");
    }
    Verify(history,revision-Base,revision);
    Check(!history.Read(revision+1,revision,out),"Future revision accepted");
}

void CheckReaders() {
    History history;
    std::uint64_t revision=1;
    Changes out;
    Write(history,revision,Base);
    Verify(history,1,revision);
    const auto cold=revision;
    Write(history,revision,Base+1);
    Check(!history.Read(cold,revision,out),"First overflow returned a partial suffix");
    Check(!history.Read(cold,revision,out),"A second viewport recovered discarded entries");
    const auto first=revision;
    Write(history,revision,Maximum/2);
    const auto second=revision;
    Write(history,revision,Maximum/2);
    Verify(history,second,revision);
    Verify(history,first,revision);
    Verify(history,second,revision);
    Write(history,revision,1);
    Check(!history.Read(first,revision,out),"Expanded window is not bounded");
    Verify(history,first+1,revision);
    history.Reset(++revision);
    Check(!history.Read(revision-1,revision,out),"Reader crossed a structural reset");
    const auto reset=revision;
    Write(history,revision,Base+1);
    Check(!history.Read(reset,revision,out),"Reset retained an expanded history");
}

void CheckCoalescing() {
    History history;
    Changes out;
    history.Append({7,2,Kind::Transform});
    history.Append({7,3,Kind::Transform});
    history.Append({7,4,Kind::Layer});
    history.Append({9,5,Kind::Transform});
    history.Append({7,6,Kind::Transform});
    Check(history.Read(1,6,out)&&out.size()==4&&out[0].Revision==3&&out[1].Kind==Kind::Layer&&
        out[2].ObjectID==9&&out[3].Revision==6,"Coalesced nonadjacent or unlike edits");
    Check(history.Read(2,6,out)&&out.front().Revision==3,"Missed a setter after an intervening read");
}

struct AllocationFailure final:std::pmr::memory_resource {
    bool Reject=false,Tripped=false;
    void* do_allocate(std::size_t size,std::size_t alignment)override {
        if(Reject){Tripped=true;throw std::bad_alloc();}
        return std::pmr::new_delete_resource()->allocate(size,alignment);
    }
    void do_deallocate(void* ptr,std::size_t size,std::size_t alignment)override {
        std::pmr::new_delete_resource()->deallocate(ptr,size,alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other)const noexcept override {return this==&other;}
};

void CheckFailure() {
    AllocationFailure resource;
    using Alloc=std::pmr::polymorphic_allocator<RenderObjectChange>;
    RenderObjectHistory<Alloc> history{Alloc(&resource)};
    std::uint64_t revision=1;
    Changes out;
    Write(history,revision,Base+1);
    Check(!history.Read(1,revision,out),"Missing overflow before allocation fault");
    const auto start=revision;
    resource.Reject=true;
    for(unsigned i=0;i<Maximum&&!resource.Tripped;++i)Write(history,revision,1);
    resource.Reject=false;
    Check(resource.Tripped&&!history.Read(start,revision,out),"Allocation failure published a suffix with holes");
    const auto resumed=revision;
    Write(history,revision,16);
    std::pmr::vector<RenderObjectChange> failed(&resource);
    resource.Tripped=false;
    resource.Reject=true;
    Check(!history.Read(resumed,revision,failed)&&failed.empty()&&resource.Tripped,
          "Failed copy published partial changes");
    resource.Reject=false;
    Verify(history,resumed,revision);
}
}

int main() {
    try {
        CheckSmallUpdates();
        CheckReaders();
        CheckCoalescing();
        CheckFailure();
        std::cout<<"PASS render history: active windows, slow readers, overflow, reset, order, allocation faults\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<'\n';return 1;
    }
}
