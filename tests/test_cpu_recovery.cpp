// Exercise the real writer with file identities, actual PLK110 OPPs and a mock sysfs.
#include "scheduler.hpp"
#include <cstdio>
#include <map>
#include <string>
#include <cstdlib>
#define REQUIRE(x) do { if(!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); return 1; } } while(0)
namespace {
struct Node {
    FILE* file=std::tmpfile();
    unsigned writes=0;
    bool offline=false, loseReply=false, ioFailure=false;
    int fd() const {return fileno(file);}
    void set(std::string s) {
        if(ftruncate(fd(),0) || pwrite(fd(),s.data(),s.size(),0)!=(ssize_t)s.size()) std::abort();
    }
    int value() const {char v[32]={}; if(pread(fd(),v,31,0)<=0) return -1; return std::atoi(v);}
    ~Node() { if(file) std::fclose(file); }
};
std::map<std::string,Node> files;
Node& n(int pol, const char* attr="scaling_max_freq") {
    return files[std::string("/sys/devices/system/cpu/cpufreq/policy")+std::to_string(pol)+"/"+attr];
}
}
extern "C" int __wrap_open(const char* path,int flags,...) {
    auto it=files.find(path);
    if(it==files.end() || (flags&O_CREAT)) {errno=ENOENT;return -1;}
    auto& node=it->second;
    if(node.offline || node.ioFailure) {errno=EBUSY;return -1;}
    if(flags&O_WRONLY) {
        node.writes++;
        if(node.loseReply) node.ioFailure=true;
        if(ftruncate(node.fd(),0)) return -1;
    }
    if(lseek(node.fd(),0,SEEK_SET)<0) return -1;
    return dup(node.fd());
}
struct AutoModeThermalTest {
    static auto ledger(const AutoModeCtl& a,int i){return a.clusterLedger_[i];}
};
struct ManualBlacklistCapTest {
    static int run() {
        for(auto& p:Config::Policy::CpuPolicy) p=-1;
        Config::Policy::CpuPolicy[0]=0; Config::Policy::CpuPolicy[1]=6;
        Schedule s(Schedule::FrequencyFixture{}); s.autoActive_.store(true);
        for (int p:{0,6}) {
            n(p,"scaling_min_freq").set(p?"768000":"787200");
            n(p,"cpuinfo_min_freq").set(p?"768000":"384000");
            n(p,"cpuinfo_max_freq").set(p?"4608000":"3628800");
            n(p,"affected_cpus").set(p?"6 7":"0 1 2 3 4 5");
            n(p).set(p?"4608000":"3628800");
        }
        n(0,"scaling_available_frequencies").set("384000 537600 691200 787200 883200 998400 1113600 1228800 1324800 1440000 1555200 1670400 1785600 1900800 1996800 2112000 2227200 2361600 2496000 2611200 2745600 2899200 3033600 3187200 3302400 3398400 3513600 3628800");
        n(6,"scaling_available_frequencies").set("768000 883200 1017600 1132800 1267200 1382400 1497600 1632000 1747200 1862400 1977600 2112000 2227200 2438400 2668800 2880000 3129600 3398400 3648000 3763200 3859200 3974400 4070400 4185600 4262400 4339200 4396800");
        s.autoFsm_.update(0,0,44,0,10);
        const auto sleep=s.autoFsm_.computeCaps(1000);
        const auto awake=AutoFsm::Caps{384000,3628800*63/100,768000,4608000*45/100,4};
        const auto video=AutoFsm::Caps{384000,3628800*35/100,768000,4608000*30/100,4};
        REQUIRE(sleep.maxL==921600 && sleep.maxB==921600);
        s.writeFsmCaps(sleep);
        REQUIRE(n(0).value()==883200 && n(6).value()==883200);
        s.writeFsmCaps(awake);
        REQUIRE(n(0).value()==2227200 && n(6).value()==1977600);
        s.writeFsmCaps(sleep);
        n(0).ioFailure=true; n(6,"affected_cpus").set("\n");
        s.writeFsmCaps(sleep); n(0).ioFailure=false;
        REQUIRE(AutoModeThermalTest::ledger(s.autoMode_,1).offline);
        REQUIRE(n(0).writes==3 && n(6).writes==3);
        n(6,"affected_cpus").set("6 7"); s.writeFsmCaps(awake);
        std::printf("after transient+offline: %d / %d\n",n(0).value(),n(6).value());
        REQUIRE(n(0).value()==2227200 && n(6).value()==1977600);
        for(int k=0;k<600;++k) {
            s.writeFsmCaps(k%2?awake:video);
            REQUIRE(n(0).value()==(k%2?2227200:1228800));
            REQUIRE(n(6).value()==(k%2?1977600:1382400));
        }
        std::puts("PASS 600 alternating awake/video targets");
        // Failed readback of an accepted command is not a reason to write blind.
        n(0).loseReply=true; s.writeFsmCaps(sleep); n(0).loseReply=false;
        REQUIRE(n(0).value()==883200);
        auto count=n(0).writes; s.writeFsmCaps(awake); REQUIRE(n(0).writes==count);
        n(0).ioFailure=false; s.writeFsmCaps(awake); s.writeFsmCaps(awake);
        REQUIRE(n(0).value()==2227200 && n(6).value()==1977600);
        // The lower outside limit must not be adopted even after matching the target.
        n(6).set("883200"); count=n(6).writes;
        s.writeFsmCaps(awake); s.writeFsmCaps(sleep); s.writeFsmCaps(awake);
        REQUIRE(n(6).writes==count && n(6).value()==883200);
        REQUIRE(AutoModeThermalTest::ledger(s.autoMode_,1).external);
        // Node replaced during offline with same path AND same value: not ours.
        s.writeFsmCaps(sleep); n(0,"affected_cpus").set("\n"); s.writeFsmCaps(awake);
        FILE* old=n(0).file; n(0).file=std::tmpfile(); n(0).set("883200"); std::fclose(old);
        n(0,"affected_cpus").set("0 1 2 3 4 5"); count=n(0).writes;
        for(int k=0;k<20;++k) s.writeFsmCaps(awake);
        REQUIRE(n(0).value()==883200 && n(0).writes==count);
        REQUIRE(n(0,"scaling_min_freq").writes==0 && n(6,"scaling_min_freq").writes==0);
        std::puts("PASS delayed ACK, lower external cap, same-value replacement, min untouched");
        return 0;
    }
};
int main(){return ManualBlacklistCapTest::run();}
