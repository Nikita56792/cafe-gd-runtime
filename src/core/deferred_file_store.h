#pragma once
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <sys/stat.h>
#ifdef __WIIU__
#include <coreinit/thread.h>
#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <malloc.h>
#endif

// Save snapshots are owned bytes, never live gameplay objects. A pending
// write/removal is immediately visible to subsequent reads in this process.
// One I/O worker serializes commits; later snapshots of a queued path coalesce.
namespace deferred_files {
using Bytes=std::vector<uint8_t>;
using Snapshot=std::shared_ptr<const Bytes>;
struct Job { std::string path; Snapshot bytes; };
struct State {
    std::unordered_map<std::string,Snapshot> overlay;
    std::unordered_map<std::string,Snapshot> pending;
    std::deque<std::string> order;
    std::unordered_set<std::string> failed;
    bool busy=false,stop=false;
    unsigned failures=0,commits=0;
#ifdef __WIIU__
    OSMutex mutex{};
    OSThread thread{};
    void* stack=nullptr;
    bool initialized=false,started=false;
#endif
};
inline State& state() { static State s; return s; }
struct Lock {
    Lock() {
#ifdef __WIIU__
        auto& s=state(); if(!s.initialized) {OSInitMutex(&s.mutex);s.initialized=true;} OSLockMutex(&s.mutex);
#endif
    }
    ~Lock() {
#ifdef __WIIU__
        OSUnlockMutex(&state().mutex);
#endif
    }
};
inline bool lookup(const std::string& path,Snapshot& bytes) {
    Lock lock; auto& cache=state().overlay;const auto found=cache.find(path);
    if(found==cache.end()) return false;
    bytes=found->second; return true; // null is a known removal
}
inline bool hasDirectory(const std::string& path) {
    Lock lock;const std::string prefix=path+(path.empty() || path.back()!='/' ? "/":"");
    for(const auto& entry:state().overlay)if(entry.second && entry.first.compare(0,prefix.size(),prefix)==0)return true;
    return false;
}
inline bool directories(const std::string& path) {
    for(size_t i=path.front()=='/' ? 1u:0u;(i=path.find('/',i))!=std::string::npos;++i) {
        const std::string dir=path.substr(0,i);
        if(dir.empty() || ::mkdir(dir.c_str(),0777)==0) continue;
        struct stat st{}; if(::stat(dir.c_str(),&st)!=0 || !S_ISDIR(st.st_mode)) return false;
    }
    return true;
}
inline bool commit(const Job& job) {
    if(!job.bytes) {
        const bool okay=std::remove(job.path.c_str())==0 || errno==ENOENT;
        const bool backup=std::remove((job.path+".openbr.bak").c_str())==0 || errno==ENOENT;
        std::remove((job.path+".openbr.tmp").c_str());return okay && backup;
    }
    if(!directories(job.path)) return false;
    const std::string temp=job.path+".openbr.tmp", backup=job.path+".openbr.bak";
    auto* f=std::fopen(temp.c_str(),"wb"); if(!f) return false;
    const bool written=std::fwrite(job.bytes->data(),1,job.bytes->size(),f)==job.bytes->size();
    const bool closed=std::fclose(f)==0;
    if(!written || !closed) {std::remove(temp.c_str());return false;}
    if(std::rename(temp.c_str(),job.path.c_str())==0) return true;
    // FSA implementations can refuse replacement by rename. Keep a recoverable
    // old file until the complete new snapshot has acquired the final name.
    std::remove(backup.c_str());
    const bool hadOld=std::rename(job.path.c_str(),backup.c_str())==0;
    if(std::rename(temp.c_str(),job.path.c_str())==0) {if(hadOld)std::remove(backup.c_str());return true;}
    if(hadOld) std::rename(backup.c_str(),job.path.c_str());
    return false;
}
inline bool drainOne() {
    Job job;
    {Lock lock;auto& s=state();if(s.order.empty()) return false;
        job.path=std::move(s.order.front());s.order.pop_front();
        job.bytes=std::move(s.pending.at(job.path));s.pending.erase(job.path);s.busy=true;}
    const bool okay=commit(job);
    {Lock lock;auto& s=state();s.busy=false;++s.commits;if(!okay){++s.failures;s.failed.insert(job.path);}else s.failed.erase(job.path);}
    return true;
}
#ifdef __WIIU__
inline int32_t worker(int32_t,const char**) {
    for(;;) {
        if(drainOne()) continue;
        {Lock lock;if(state().stop) break;}
        OSSleepTicks(OSMillisecondsToTicks(2));
    }
    return 0;
}
inline bool startWorker() {
    auto& s=state();if(s.started) return true;
    {Lock lock;s.stop=false;}
    constexpr unsigned stackBytes=64u*1024u;
    if(!s.stack) s.stack=memalign(32,stackBytes);
    if(!s.stack) return false;
    s.started=OSCreateThread(&s.thread,worker,0,nullptr,static_cast<char*>(s.stack)+stackBytes,
        stackBytes,24,OS_THREAD_ATTRIB_AFFINITY_CPU2);
    if(s.started) OSResumeThread(&s.thread);
    return s.started;
}
#endif
inline bool put(const std::string& path,Snapshot bytes) {
    if(path.empty()) return false;
#ifdef __WIIU__
    const bool asynchronous=startWorker();
#elif defined(OPENBR_DEFERRED_FILE_MANUAL)
    const bool asynchronous=true;
#else
    const bool asynchronous=false;
#endif
    {Lock lock;auto& s=state();
        if(auto it=s.overlay.find(path);!s.failed.count(path) && it!=s.overlay.end() &&
            ((!bytes && !it->second) || (bytes && it->second && *bytes==*it->second))) return true;
        s.overlay[path]=bytes;
        if(!s.pending.count(path)) s.order.push_back(path);
        s.pending[path]=std::move(bytes);}
    if(!asynchronous) while(drainOne()) {}
    return true;
}
inline bool write(const std::string& path,const void* data,size_t size) {
    auto bytes=std::make_shared<Bytes>();
    if(size) bytes->assign(static_cast<const uint8_t*>(data),static_cast<const uint8_t*>(data)+size);
    return put(path,std::move(bytes));
}
inline bool remove(const std::string& path) {return put(path,{});}
inline Snapshot read(const std::string& path) {
    Snapshot bytes;if(lookup(path,bytes)) return bytes;
    auto* f=std::fopen(path.c_str(),"rb");
    if(!f) f=std::fopen((path+".openbr.bak").c_str(),"rb");
    if(!f) return {};
    std::fseek(f,0,SEEK_END);const long size=std::ftell(f);std::rewind(f);
    if(size<0 || size>32*1024*1024) {std::fclose(f);return {};}
    auto data=std::make_shared<Bytes>(size);
    const bool okay=std::fread(data->data(),1,data->size(),f)==data->size();std::fclose(f);
    if(!okay)return {};
    {Lock lock;state().overlay.emplace(path,data);}
    return data;
}
inline std::vector<std::string> cachedFiles(const std::string& directory) {
    std::vector<std::string> names;Lock lock;
    const std::string prefix=directory+(directory.empty() || directory.back()!='/' ? "/" : "");
    for(const auto& entry:state().overlay) if(entry.second && entry.first.compare(0,prefix.size(),prefix)==0) {
        auto name=entry.first.substr(prefix.size());if(name.find('/')==std::string::npos)names.push_back(std::move(name));
    }
    return names;
}
inline bool isBusy() {
    Lock lock;
    auto& s = state();
    return s.busy || !s.order.empty();
}
inline bool flush() {
    {Lock lock;auto& s=state();for(const auto& path:s.failed) if(!s.pending.count(path)) {
        s.order.push_back(path);s.pending[path]=s.overlay.at(path);
    }}
#ifdef __WIIU__
    if(state().started) {
        for(;;) {{Lock lock;if(!state().busy && state().order.empty()) break;} OSSleepTicks(OSMillisecondsToTicks(2));}
    } else
#endif
    {while(drainOne()) {}}
    Lock lock;return state().failed.empty();
}
inline bool shutdown() {
    const bool okay=flush();
#ifdef __WIIU__
    auto& s=state();if(s.started) {
        {Lock lock;s.stop=true;}
        OSJoinThread(&s.thread,nullptr);s.started=false;free(s.stack);s.stack=nullptr;
    }
#endif
    return okay;
}
}
