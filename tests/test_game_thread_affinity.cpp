#include "GameThreadAffinity.hpp"
#include <cstdio>
#include <map>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

using namespace kin;

AffinityMask mask(std::initializer_list<int> cpus) {
    AffinityMask result;
    for (int cpu : cpus) result.set(cpu);
    return result;
}

struct Mock {
    std::optional<AffinityProcess> process = AffinityProcess{20, 100, "com.example.game"};
    std::optional<AffinityMask> fast = mask({2, 5, 9});
    std::vector<AffinityThread> threads{{21, 110}, {22, 111}};
    std::map<int, AffinityMask> allowed{{21, mask({0, 2, 5, 7})}, {22, mask({0, 9})}};
    std::vector<std::pair<int, AffinityMask>> writes;
    int probes = 0;
    bool reject = false;
    bool transient = false;
    std::optional<AffinityProcess> foregroundProcess(std::string_view) { ++probes; return process; }
    auto performanceCpus() { return fast; }
    auto renderThreads(const AffinityProcess&) { return threads; }
    std::optional<AffinityMask> getAffinity(const AffinityProcess& owner, const AffinityThread& thread) {
        if (owner != process || std::find(threads.begin(), threads.end(), thread) == threads.end()) return {};
        return allowed.at(thread.tid);
    }
    bool setAffinity(const AffinityProcess& owner, const AffinityThread& thread, const AffinityMask& expected,
                     const AffinityMask& next) {
        if (reject || getAffinity(owner, thread) != expected) return false;
        allowed[thread.tid] = next;
        writes.emplace_back(thread.tid, next);
        return true;
    }
    AffinityRestore restore(const AffinityProcess& owner, const AffinityThread& thread,
                            const AffinityMask& installed, const AffinityMask& before) {
        if (transient || reject) return AffinityRestore::Retry;
        setAffinity(owner, thread, installed, before);
        return AffinityRestore::Finished;
    }
};

int main() {
    const ForegroundObservation game{"com.example.game", {}, ForegroundOrigin::Accessibility};
    const GameAffinityConfig enabled{true, {"com.example.game"}, {}};
    Mock io;
    GameThreadAffinity affinity;
    long long now = 0;
    auto update = [&](int screen = 1, bool fresh = true) { affinity.update(io, screen, game, fresh, now += 2000); };
    update();
    CHECK(io.probes == 0 && io.writes.empty());     // Default off, no extra probes.
    affinity.configure(io, enabled);
    affinity.update(io, 1, {"com.example.game.other", {}, ForegroundOrigin::Accessibility}, true, now);
    affinity.update(io, 1, {"com.example.game:renderer", {}, ForegroundOrigin::Accessibility}, true, now);
    affinity.update(io, 1, {game.package, {}, ForegroundOrigin::TopAppCpuset}, true, now);
    affinity.update(io, 1, {game.package, "com.example.*", ForegroundOrigin::Accessibility}, true, now);
    update(1, false);
    update(0);
    update(-1);
    CHECK(io.probes == 0 && io.writes.empty());
    affinity.configure(io, {true, {"com.example.game"}, {"com.example.game"}});
    update();
    CHECK(io.probes == 0 && io.writes.empty());     // Separate exact blacklist.
    affinity.configure(io, enabled);
    update();
    CHECK(io.writes.size() == 1 && io.allowed[21] == mask({2, 5})); // Strict intersection, no CPU 9 added.
    CHECK(io.allowed[22] == mask({0, 9}));           // Never serialize a game onto one CPU.
    update();
    CHECK(io.writes.size() == 1);                  // No per-tick rewrite.
    update(0);
    CHECK(io.writes.size() == 2 && io.allowed[21] == mask({0, 2, 5, 7}));

    update();
    io.allowed[21] = mask({2, 7});                  // External owner supersedes Kin.
    update();
    affinity.configure(io, {});
    CHECK(io.writes.size() == 3 && io.allowed[21] == mask({2, 7}));
    io.allowed[21] = mask({0, 2, 5, 7});
    affinity.configure(io, enabled);
    update();
    io.threads[0].start = 120;                      // Same TID, new incarnation, same numerical mask.
    affinity.stop(io);
    CHECK(io.writes.size() == 4 && io.allowed[21] == mask({2, 5}));

    io.allowed[21] = mask({0, 2, 5});
    update();
    io.process->start = 200;                       // Same PID, different leader identity.
    affinity.stop(io);
    CHECK(io.writes.size() == 5 && io.allowed[21] == mask({2, 5}));
    io.allowed[21] = mask({0, 2, 5});
    update();
    affinity.configure(io, {});                   // Disable, independent of scheduling mode.
    CHECK(io.writes.size() == 7 && io.allowed[21] == mask({0, 2, 5}));

    affinity.configure(io, enabled);
    io.fast.reset();
    update();
    io.fast = mask({2, 5});
    io.reject = true;                              // Kernel denies write, no ownership acquired.
    update();
    affinity.stop(io);
    CHECK(io.writes.size() == 7);

    io.reject = false;
    update();
    CHECK(io.writes.size() == 8 && io.allowed[21] == mask({2, 5}));
    io.transient = true;
    affinity.configure(io, {});
    CHECK(affinity.pendingRestore() && io.writes.size() == 8);
    update(0);
    CHECK(affinity.pendingRestore() && io.writes.size() == 8);
    io.transient = false;
    update(0);
    CHECK(!affinity.pendingRestore() && io.writes.size() == 9 && io.allowed[21] == mask({0, 2, 5}));
    return 0;
}
