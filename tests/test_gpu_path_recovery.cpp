// Host-only: compile with -static-libstdc++ -static-libgcc -pthread and
// -Wl,--wrap=open,--wrap=access,--wrap=chmod,--wrap=opendir,--wrap=clock_gettime.
// Every device path is denied or mapped to anonymous temporary files.
#include "Function.hpp"
#include <map>
#include <string>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)
namespace {
struct Node { int fd = -1; int error = 0, writeError = 0; unsigned writes = 0; };
std::map<std::string, Node> nodes;
long long nowMs = 100000;
unsigned scans = 0, legacyOpens = 0;
const std::string a = "/sys/class/devfreq/13000000.mali/";
const std::string b = "/sys/class/devfreq/13040000.mali/";
void set(const std::string& path, const char* value) {
    auto& n = nodes[path];
    if (n.fd < 0) { char file[] = "/tmp/kin-gpu-path-XXXXXX"; n.fd = mkstemp(file); unlink(file); }
    if (n.fd < 0 || ftruncate(n.fd, 0) || pwrite(n.fd, value, strlen(value), 0) != (ssize_t)strlen(value)) std::abort();
    n.error = 0;
}
int get(const std::string& path) {
    char buf[64]{};
    if (pread(nodes.at(path).fd, buf, sizeof(buf)-1, 0) <= 0) return -1;
    return std::atoi(buf);
}
void group(const std::string& root, const char* opps, const char* max) {
    set(root + "min_freq", "200000000\n");
    set(root + "max_freq", max);
    set(root + "available_frequencies", opps);
}
void reset() {
    for (auto& [path, n] : nodes) { (void)path; close(n.fd); }
    nodes.clear(); scans = legacyOpens = 0; nowMs += 100000;
}
int replacement(int missing) {
    reset();
    group(a, "200000000 400000000 800000000\n", "800000000\n");
    Function f;
    f.gpuFreqControlCustom("", "400");
    CHECK(get(a + "max_freq") == 400000000);
    for (auto& [path, n] : nodes) { (void)path; n.error = missing; }
    // The replacement starts at the same numeric cap; ownership must NOT survive.
    group(b, "200000000 300000000 400000000 900000000\n", "400000000\n");
    f.gpuFreqControlCustom("", "900");
    const unsigned initialScans = scans;
    for (int i=0; i<40; ++i) f.gpuFreqControlCustom("", "900");
    CHECK(scans == initialScans && legacyOpens == 0);
    nowMs += 30001;
    f.gpuFreqControlCustom("", "900");
    CHECK(get(b + "max_freq") == 400000000 && nodes[b + "max_freq"].writes == 0);
    CHECK(f.gpuHwMaxMhz() == 900); // OPPs must come from B, not cached A.
    f.gpuFreqControlCustom("", "350");
    CHECK(get(b + "max_freq") == 300000000);
    CHECK(get(a + "max_freq") == 400000000 && legacyOpens == 0);
    return 0;
}
int transient(int error) {
    reset();
    group(a, "200000000 400000000 800000000\n", "800000000\n");
    group(b, "200000000 300000000 900000000\n", "900000000\n");
    Function f;
    f.gpuFreqControlCustom("", "400");
    nodes[a + "max_freq"].error = error;
    nowMs += 31000;
    f.gpuFreqControlCustom("", "800");
    nodes[a + "max_freq"].error = 0;
    f.gpuFreqControlCustom("", "800");
    CHECK(get(a + "max_freq") == 400000000); // unknown readback revokes proof
    CHECK(nodes[b + "max_freq"].writes == 0 && scans == 1 && legacyOpens == 0);
    f.gpuFreqControlCustom("", "200");
    CHECK(get(a + "max_freq") == 200000000);
    return 0;
}
int writeFailure(int error, bool removed) {
    reset();
    group(a, "200000000 400000000 800000000\n", "800000000\n");
    group(b, "200000000 300000000 900000000\n", "900000000\n");
    Function f;
    f.gpuFreqControlCustom("", "400");
    nodes[a + "max_freq"].writeError = error;
    f.gpuFreqControlCustom("", "800");
    CHECK(get(a + "max_freq") == 400000000);
    nodes[a + "max_freq"].writeError = 0;
    if (removed) {
        for (auto& [path, n] : nodes) if (path.starts_with(a)) n.error = error;
        f.gpuFreqControlCustom("", "300");
        CHECK(nodes[b + "max_freq"].writes == 0 && legacyOpens == 0);
        nowMs += 30001;
        f.gpuFreqControlCustom("", "300");
        CHECK(get(b + "max_freq") == 300000000 && f.gpuHwMaxMhz() == 900);
    } else {
        f.gpuFreqControlCustom("", "800");
        CHECK(get(a + "max_freq") == 800000000);
        CHECK(nodes[b + "max_freq"].writes == 0 && scans == 1);
    }
    CHECK(legacyOpens == 0);
    return 0;
}
}
extern "C" int __wrap_open(const char* path, int flags, ...) {
    auto i = nodes.find(path);
    if (i == nodes.end()) { if (strstr(path, "kgsl") || strstr(path, "gpufreq")) ++legacyOpens; errno=ENOENT; return -1; }
    if (i->second.error) { errno=i->second.error; return -1; }
    if ((flags & O_WRONLY) && i->second.writeError) { errno=i->second.writeError; return -1; }
    if (flags & O_WRONLY) ++i->second.writes;
    lseek(i->second.fd, 0, SEEK_SET);
    return dup(i->second.fd);
}
extern "C" int __wrap_access(const char* path, int) {
    auto i=nodes.find(path);
    if (i == nodes.end()) { errno=ENOENT; return -1; }
    if (i->second.error) { errno=i->second.error; return -1; }
    return 0;
}
extern "C" int __wrap_chmod(const char*, mode_t) { errno=EACCES; return -1; }
extern "C" DIR* __wrap_opendir(const char*) { ++scans; errno=ENOENT; return nullptr; }
extern "C" int __real_clock_gettime(clockid_t, timespec*);
extern "C" int __wrap_clock_gettime(clockid_t clock, timespec* ts) {
    if (clock != CLOCK_MONOTONIC) return __real_clock_gettime(clock, ts);
    ts->tv_sec=nowMs/1000; ts->tv_nsec=nowMs%1000*1000000; return 0;
}
int main() {
    if (replacement(ENOENT) || replacement(ENOTDIR) || transient(EBUSY) || transient(EACCES) ||
        writeFailure(EBUSY, false) || writeFailure(EACCES, false) ||
        writeFailure(ENOENT, true) || writeFailure(ENOTDIR, true)) return 1;
    reset();
    puts("PASS Mali Function: same-group replacement, bounded re-probe, ownership/OPP reset and transient errors");
}
