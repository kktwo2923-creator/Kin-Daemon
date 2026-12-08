#include "GpuLimitGuard.hpp"

#include <cstdio>
#include <utility>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

namespace {
using kin::GpuHz;
using Write = std::pair<bool, GpuHz>; // true = max; false = min
constexpr GpuHz low = 219'750'000;
constexpr GpuHz mid = 455'250'000;
constexpr GpuHz high = 680'125'000;
constexpr GpuHz top = 970'500'000;

struct Devfreq {
    GpuHz min = low;
    GpuHz max = top;
    GpuHz lowerOnMinRead = 0, lowerOnMinWrite = 0;
    GpuHz forcedMaxReadback = 0;
    bool failMaxWrite = false;
    std::vector<Write> writes;

    bool tick(kin::MaliGpuLimitGuard& guard, const kin::MaliOpps& opps, int minMhz, int maxMhz) {
        return guard.apply(minMhz, maxMhz, opps, [this](bool maximum) {
            if (!maximum && lowerOnMinRead) max = std::exchange(lowerOnMinRead, 0);
            return maximum ? max : min;
        }, [this](bool maximum, GpuHz value) {
            writes.emplace_back(maximum, value); // record attempts, including failed writes
            if (maximum) {
                if (failMaxWrite || value < min) return false;
                max = forcedMaxReadback ? forcedMaxReadback : value;
            } else {
                if (value > max) return false;
                min = value;
                if (lowerOnMinWrite) max = std::exchange(lowerOnMinWrite, 0);
            }
            return true;
        });
    }
};
} // namespace

int main() {
    kin::MaliOpps opps;
    CHECK(opps.parse("970500000 219750000\n 455250000\t680125000\r\n455250000"));
    CHECK(opps.floor(680'000'000) == mid && opps.ceil(680'000'000) == high);
    CHECK(kin::parseGpuHz("\t2500125000\n") == 2'500'125'000LL);
    CHECK(!kin::parseGpuHz("455250") && !kin::parseGpuHz("455250000Hz") && !kin::parseGpuHz("0"));
    kin::MaliOpps badOpps = opps;
    CHECK(!badOpps.parse("970500000 680125000 455250") && badOpps.count == 0);

    // A non-OPP upper target is rounded down, and a conflicting managed min is lowered first.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        dev.min = high;
        CHECK(dev.tick(guard, opps, 900, 680));
        CHECK((dev.writes == std::vector<Write>{{false, mid}, {true, mid}}));
        dev.writes.clear();
        for (int tick = 0; tick < 40; ++tick) CHECK(!dev.tick(guard, opps, 900, 680));
        CHECK(dev.writes.empty());
    }

    // External thermal/ROM limit arrives after Kin's own cap. Periodic ticks never raise it.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(dev.tick(guard, opps, 0, 700) && dev.max == high);
        dev.max = mid;
        dev.writes.clear();
        for (int tick = 0; tick < 40; ++tick) CHECK(!dev.tick(guard, opps, 0, 700));
        CHECK(dev.writes.empty() && dev.max == mid);
        CHECK(!dev.tick(guard, opps, 0, 971)); // higher resume target still honors external lower
        CHECK(dev.writes.empty() && dev.max == mid);
        dev.max = top; // ROM releases its cap; current value is now too high for a new tighter target
        CHECK(dev.tick(guard, opps, 0, 700));
        CHECK((dev.writes == std::vector<Write>{{true, high}}));
    }

    // A min-only tick must independently read the live max, clamp min, and never write max.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(dev.tick(guard, opps, 0, 700));
        dev.max = 500'000'000; // external cap between OPPs; floor, never round upward to high
        dev.writes.clear();
        CHECK(dev.tick(guard, opps, 800, 0));
        CHECK((dev.writes == std::vector<Write>{{false, mid}}));
        dev.writes.clear();
        CHECK(!dev.tick(guard, opps, 800, 0));
        dev.max = high; // equality after an observed mismatch does not restore ownership
        CHECK(!dev.tick(guard, opps, 0, 971));
        CHECK(dev.writes.empty());
    }

    // Resume may release a cap we actually wrote and read back, with max raised before min.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(dev.tick(guard, opps, 500, 500));
        CHECK(dev.max == mid && dev.min == mid);
        dev.writes.clear();
        CHECK(dev.tick(guard, opps, 600, 971));
        CHECK((dev.writes == std::vector<Write>{{true, top}, {false, high}}));

        kin::MaliGpuLimitGuard restarted;
        dev.max = high;
        dev.writes.clear();
        CHECK(!dev.tick(restarted, opps, 0, 700)); // observed equality is not a write
        CHECK(!dev.tick(restarted, opps, 0, 971));
        CHECK(dev.writes.empty() && dev.max == high);
    }

    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        dev.forcedMaxReadback = mid;
        CHECK(dev.tick(guard, opps, 0, 700) && dev.max == mid);
        dev.writes.clear();
        CHECK(!dev.tick(guard, opps, 0, 971));
        CHECK(dev.writes.empty()); // successful write with clamped readback confers no ownership
    }

    // A transient failed release must retry the SAME target while our old cap is
    // still confirmed. A different/unknown observation must permanently revoke proof.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(dev.tick(guard, opps, 0, 500) && dev.max == mid);
        dev.failMaxWrite = true;
        CHECK(!dev.tick(guard, opps, 0, 971));
        CHECK(!dev.tick(guard, opps, 0, 971));
        dev.failMaxWrite = false;
        dev.writes.clear();
        CHECK(dev.tick(guard, opps, 0, 971));
        CHECK((dev.writes == std::vector<Write>{{true, top}}));
    }
    for (const GpuHz observed : {low, GpuHz{0}}) {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(dev.tick(guard, opps, 0, 500));
        CHECK(!guard.apply(0, 971, opps,
            [&](bool) { return dev.max; },
            [&](bool, GpuHz) { dev.max = observed; return false; }));
        dev.max = mid; // returning to an old value cannot recreate lost ownership
        dev.writes.clear();
        for (int tick = 0; tick < 40; ++tick) CHECK(!dev.tick(guard, opps, 0, 971));
        CHECK(dev.writes.empty());
    }

    // A missing limit or OPP table is not a license to write. A cap below every OPP
    // cannot be honored, so it must not accidentally leave a requested min unconstrained.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        CHECK(!dev.tick(guard, badOpps, 500, 700));
        dev.max = 0;
        CHECK(!dev.tick(guard, opps, 500, 700));
        dev.max = top;
        CHECK(!dev.tick(guard, opps, 500, 100));
        CHECK(dev.writes.empty());
    }

    // Do not use a stale ceiling from before another sysfs operation.
    {
        kin::MaliGpuLimitGuard guard;
        Devfreq dev;
        dev.lowerOnMinRead = mid;
        CHECK(dev.tick(guard, opps, 800, 0));
        CHECK((dev.writes == std::vector<Write>{{false, mid}}));
        dev.max = top;
        dev.writes.clear();
        dev.lowerOnMinWrite = low;
        CHECK(dev.tick(guard, opps, 200, 700));
        CHECK((dev.writes == std::vector<Write>{{false, low}}));
        CHECK(dev.max == low);
    }

    std::puts("PASS Mali GPU: periodic/min-only external caps, exact OPP alignment, ownership and resume");
}
