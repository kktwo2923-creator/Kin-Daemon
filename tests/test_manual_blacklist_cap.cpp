#include "scheduler.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)
namespace {
struct Node { int fd = -1; unsigned writes = 0; };
std::map<std::string, Node> nodes;
constexpr auto kRoot = "/sys/devices/system/cpu/cpufreq/policy0/";
std::string path(const char* tail) { return std::string(kRoot) + tail; }
void set(const char* name, const char* value) {
    auto& node = nodes[path(name)];
    if (node.fd < 0) {
        char file[] = "/tmp/kin-frequency-cap-XXXXXX";
        node.fd = mkstemp(file);
        if (node.fd < 0) std::abort();
        unlink(file);
    }
    if (ftruncate(node.fd, 0) || pwrite(node.fd, value, strlen(value), 0) != (ssize_t)strlen(value)) std::abort();
}
int get(const char* name) {
    const auto& node = nodes.at(path(name));
    char b[32]{};
    if (pread(node.fd, b, sizeof(b)-1, 0) <= 0) return -1;
    return std::atoi(b);
}
}

extern "C" int __wrap_open(const char* file, int flags, ...) {
    // Deny all real node access; only anonymous test nodes may be opened.
    auto i = nodes.find(file);
    if (i == nodes.end() || (flags & O_CREAT)) { errno=ENOENT; return -1; }
    if (flags & O_WRONLY) {
        ++i->second.writes;
        // sysfs store replaces a value; an ordinary file must not leave an old suffix.
        if (ftruncate(i->second.fd, 0) != 0) return -1;
    }
    if (lseek(i->second.fd, 0, SEEK_SET) < 0) return -1;
    return dup(i->second.fd);
}

struct ManualBlacklistCapTest {
    static int run() {
        // Never call Schedule's live initialization (construct with the test-only tag).
        Schedule s(Schedule::FrequencyFixture{});
        for (auto& policy : Config::Policy::CpuPolicy) policy = -1;
        Config::Policy::CpuPolicy[0] = 0;
        Config::Performances::MaxFreq[0] = "1490000";
        s.blacklistReleased = true;
        set("affected_cpus", "0");
        set("scaling_available_frequencies", "400000 900000 1400000 1600000 3000000");
        set("scaling_min_freq", "400000");
        set("scaling_max_freq", "3000000");
        set("scaling_governor", "walt");
        CHECK(s.enforceState() && get("scaling_max_freq") == 1400000);
        const int capFd = nodes.at(path("scaling_max_freq")).fd;
        struct stat st{};
        CHECK(fstat(capFd, &st) == 0 && (st.st_mode & 0777) == 0600);
        set("scaling_max_freq", "900000");
        CHECK(!s.enforceState() && get("scaling_max_freq") == 900000);
        set("scaling_max_freq", "3000000");
        set("scaling_min_freq", "1600000");
        CHECK(!s.enforceState() && get("scaling_max_freq") == 3000000);
        CHECK(nodes.at(path("scaling_min_freq")).writes == 0);
        CHECK(nodes.at(path("scaling_governor")).writes == 0);
        // No other mode's caps or external node writes in this watchdog.
        s.autoActive_.store(true);
        set("scaling_min_freq", "400000");
        CHECK(!s.enforceState() && get("scaling_max_freq") == 3000000);
        CHECK(nodes.at(path("scaling_max_freq")).writes == 1);
        s.autoActive_.store(false);
        // A cap explicitly written by Kin must be releasable on switching to FSM;
        // otherwise every later higher auto target would mistake it for an external cap.
        s.blacklistReleased = false;
        s.FreqWriter(0, "400000", "1490000", "");
        CHECK(get("scaling_max_freq") == 1400000);
        s.writeFsmCaps(AutoFsm::Caps{400000, 1600000, 400000, 1600000, 0});
        CHECK(get("scaling_max_freq") == 1600000);
        set("scaling_max_freq", "900000");
        s.writeFsmCaps(AutoFsm::Caps{400000, 3000000, 400000, 3000000, 0});
        CHECK(get("scaling_max_freq") == 900000);
        // Governor/min drift must not cause whole-profile max writes that lift a
        // simultaneously lower ROM cap on ordinary (non-blacklisted) foregrounds.
        s.lastGovernor[0] = "walt";
        s.lastMinFreq[0] = "400000";
        s.lastMaxFreq[0] = "1600000";
        set("scaling_governor", "performance");
        set("scaling_min_freq", "1400000");
        CHECK(s.enforceState());
        CHECK(get("scaling_max_freq") == 900000);
        CHECK(get("scaling_min_freq") == 400000);
        // The first table read may be missing. Once it appears, manual watchdog
        // must re-align its cached raw target, not only load the table for diagnostics.
        s.cpuOpp_[0] = {};
        set("scaling_available_frequencies", "");
        set("scaling_max_freq", "3000000");
        s.FreqWriter(0, "400000", "1490000", "");
        CHECK(get("scaling_max_freq") == 1490000);
        set("scaling_available_frequencies", "400000 900000 1400000 1600000 3000000");
        s.cpuOpp_[0].retryAtMs = 0;
        set("scaling_max_freq", "3000000");
        CHECK(s.enforceState());
        CHECK(get("scaling_max_freq") == 1400000);
        return 0;
    }
};
int main() {
    const auto result=ManualBlacklistCapTest::run();
    for (const auto& item : nodes) close(item.second.fd);
    if (!result) std::puts("PASS: blacklisted manual foreground still guards only the global CPU ceiling");
    return result;
}
