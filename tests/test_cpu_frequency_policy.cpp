#include "CpuFrequencyPolicy.hpp"
#include <cstdio>
#include <string>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"%d: %s\n",__LINE__,#x); return 1; } } while(0)

int main() {
    using namespace kin;
    const auto table = parseCpuOpps("3000000 400000\n1600000 1200000 1600000\t800000\n");
    CHECK(table == (std::vector<int>{400000,800000,1200000,1600000,3000000}));
    std::string longTable;
    for (int i=300000;i<=3000000;i+=15000) longTable += std::to_string(i) + " ";
    CHECK(longTable.size() > 255 && parseCpuOpps(longTable).back()==3000000);
    CHECK(parseCpuOpps(longTable + "invalid").empty());
    CHECK(parseCpuOpps(" ").empty() && parseCpuOpps("10000001 400000").empty());
    CHECK(cpuKHz("1600000\n") == 1600000 && cpuKHz("1600MHz") == -1);
    CHECK(alignCpuLimits(table,510000,1590000) == (CpuLimits{800000,1200000}));
    CHECK(alignCpuLimits(table,1550000,1590000) == (CpuLimits{1200000,1200000}));
    CHECK(alignCpuLimits(table,0,384000) == (CpuLimits{0,400000}));
    CHECK(alignCpuLimits({},-1,1700000) == (CpuLimits{-1,1700000}));

    OwnedCpuCap cap;
    int live=1600000, floor=400000, writes=0;
    const auto read = [&] { return live; };
    const auto put = [&](int v) { ++writes; live=v; return true; };
    CHECK(cap.enforce(2000000,floor,read,put).action==CpuCapAction::ExternalLower && writes==0);
    // New target must compare to CURRENT readback; no 7-tick skip using an old judgement.
    auto result=cap.enforce(1200000,floor,read,put);
    CHECK(result.wrote && result.readback==1200000 && writes==1);
    result=cap.enforce(1600000,floor,read,put);
    CHECK(result.action==CpuCapAction::RelaxOwned && result.wrote && live==1600000 && writes==2);
    result=cap.enforce(2000000,floor,read,[](int) { return false; });
    CHECK(result.action==CpuCapAction::WriteFailed && live==1600000);
    CHECK(cap.enforce(2000000,floor,read,[](int) { return false; }).action==CpuCapAction::WriteFailed);
    live=800000;
    CHECK(cap.enforce(2000000,floor,read,put).action==CpuCapAction::ExternalLower && writes==2);
    live=3000000; floor=1600000;
    CHECK(cap.enforce(1200000,floor,read,put).action==CpuCapAction::FloorConflict && writes==2);
    floor=400000;
    result=cap.enforce(1200000,floor,read,[&](int) { ++writes; return false; });
    CHECK(result.action==CpuCapAction::WriteFailed && result.attempted && !result.wrote && live==3000000);
    CHECK(cap.enforce(1200000,floor,read,put,false).wrote && live==1200000);
    CHECK(!cap.enforce(1600000,floor,read,put,false).attempted && live==1200000); // manual watchdog never raises
    live=-1;
    CHECK(cap.enforce(1600000,floor,read,put).action==CpuCapAction::Unreadable);
    live=1200000;
    CHECK(!cap.enforce(1600000,floor,read,put).attempted); // unknown sample invalidated write proof
    live=3000000;
    result=cap.enforce(1200000,floor,read,[&](int) { live=800000; return true; });
    CHECK(result.action==CpuCapAction::WriteMismatch && result.readback==800000);
    CHECK(!cap.enforce(1600000,floor,read,put).attempted); // a mismatched readback is not our cap
    std::puts("PASS: OPPs, immediate tightening, proven relaxation, external ceiling and floor conflict");
}
