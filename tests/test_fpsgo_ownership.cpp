#include "FpsgoOwnership.hpp"
#include <cstdio>
#include <string>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"%d: %s\n",__LINE__,#x); return 1; } } while (0)
int main() {
    kin::FpsgoOwnership fpsgo;
    int writes=0;
    std::string node="2";
    auto read=[&] { return node; };
    auto write=[&](const std::string& v) { ++writes; node=v; return true; };
    CHECK(!fpsgo.update(false,read,write) && node=="2" && writes==0);
    CHECK(fpsgo.update(true,read,write) && node=="1" && writes==1);
    CHECK(!fpsgo.update(true,read,write) && writes==1);
    CHECK(fpsgo.update(false,read,write) && node=="2" && writes==2);
    node="1";
    CHECK(!fpsgo.update(true,read,write) && !fpsgo.update(false,read,write) && writes==2);
    node="unsupported";
    CHECK(!fpsgo.update(true,read,write) && writes==2);
    fpsgo.update(false,read,write);
    node="0";
    CHECK(fpsgo.update(true,read,write) && writes==3);
    node="2";  // ROM changed the force value after our write.
    CHECK(!fpsgo.update(false,read,write) && node=="2" && writes==3);
    CHECK(fpsgo.update(true,read,write) && writes==4);
    node.clear();
    CHECK(!fpsgo.update(false,read,write) && writes==4);
    node="1";
    CHECK(fpsgo.update(false,read,write) && node=="2" && writes==5);
    // A possibly accepted write must remain restorable if just the follow-up read failed.
    node="0";
    auto busy=[&](const std::string& v) { ++writes; node.clear(); return v=="1"; };
    CHECK(!fpsgo.update(true,read,busy) && writes==6);
    node="1";
    CHECK(fpsgo.update(false,read,write) && node=="0" && writes==7);
    std::puts("PASS: FPSGO only restores its own force-on, keeps ROM state and retries unreadable restore");
}
