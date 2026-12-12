// Exercise real AutoModeCtl sampling with anonymous temporary files, never real sysfs.
#include "AutoMode.hpp"

#include <unordered_map>

struct AutoModeThermalTest {
    static void skipModelIO(AutoModeCtl& ctl) {
        ctl.stateLoaded_ = true;
        ctl.modelMeta_.configHash = ctl.learningConfigHash();
    }
    static void closeFds(AutoModeCtl& ctl) {
        if (!ctl.fdInit_) return;
        for (int fd : ctl.cachedFd_) if (fd >= 0) close(fd);
    }
    static int cpuSlotsUsed(const AutoModeCtl& ctl) {
        int n = 0;
        if (ctl.fdInit_) {
            for (int i = 21; i <= 44; ++i) if (ctl.cachedFd_[i] >= 0) ++n;
        }
        return n;
    }
    static ssize_t readSlot(AutoModeCtl& ctl, int slot) {
        char buf[64];
        return ctl.preadFd(slot, "/test/override-a", buf, sizeof(buf));
    }
};

namespace {
#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); \
} } while (0)

struct Node {
    FILE* file = std::tmpfile();
    int opens = 0;
    ~Node() { if (file) std::fclose(file); }
};
std::unordered_map<std::string, Node> nodes;

void set(const std::string& path, const std::string& value) {
    FILE* fp = nodes[path].file;
    CHECK(fp);
    const int fd = fileno(fp);
    CHECK(ftruncate(fd, 0) == 0);
    CHECK(pwrite(fd, value.data(), value.size(), 0) == static_cast<ssize_t>(value.size()));
}

std::string zonePath(int zone, const char* attr) {
    return "/sys/class/thermal/thermal_zone" + std::to_string(zone) + "/" + attr;
}
void zone(int id, const std::string& name, int c) {
    set(zonePath(id, "type"), name + '\n');
    set(zonePath(id, "temp"), std::to_string(c * 1000) + '\n');
}

struct Controller {
    explicit Controller(Logger& logger) : ctl(logger) { AutoModeThermalTest::skipModelIO(ctl); }
    ~Controller() { AutoModeThermalTest::closeFds(ctl); nodes.clear(); }
    AutoModeCtl ctl;
};

void mtk(Logger& logger) {
    Controller fixture(logger);
    for (int i = 0; i < 4; ++i) zone(i + 2, "cpu-little-core" + std::to_string(i), 47);
    for (int i = 0; i < 6; ++i) zone(i + 20, "cpu-medium-core" + std::to_string(i / 2 + 4) + "-" + std::to_string(i % 2), 61);
    zone(100, "cpu-big-core7-0", 84);
    zone(127, "CPU-BIG-CORE7-1", 89);
    for (int i = 0; i < 4; ++i) zone(i + 113, "cpu-dsu" + std::to_string(i), 55);
    zone(43, "gpu", 120);
    CHECK(fixture.ctl.sample().tempC == 89);  // late big pair corroborates a hot cold-start
    CHECK(AutoModeThermalTest::cpuSlotsUsed(fixture.ctl) == 16);
    CHECK(nodes.at(zonePath(43, "temp")).opens == 0);
}

void plk110(Logger& logger) {
    Controller fixture(logger);
    auto& ctl = fixture.ctl;
    for (int cluster = 0; cluster < 2; ++cluster) {
        const auto id = std::to_string(cluster) + "-";
        for (int i = 0; i < 2; ++i) {
            zone((cluster ? 17 : 0) + i, "cpullc-" + id + std::to_string(i), 43);
            for (int core = 0; core < (cluster ? 2 : 6); ++core)
                zone((cluster ? 24 : 5) + 2 * core + i,
                     "cpu-" + id + std::to_string(core) + "-" + std::to_string(i), 43);
        }
    }
    set(zonePath(27, "temp"), "44800\n");
    zone(55, "cpu-hw-trip-0", 95); zone(56, "cpu-hw-trip-1", 95);
    zone(60, "shell_front", 33); zone(64, "shell_frame", 33); zone(67, "shell_back", 33);
    for (int z : {55, 56, 60, 64, 67}) set(zonePath(z, "mode"), "disabled\n");

    const auto cool = ctl.sample();
    const int td = ctl.thermalDecisionC(cool);
    std::printf("PLK110: junction=%d skin=%d decision=%d slots=%d\n", cool.tempC, cool.skinC,
                td, AutoModeThermalTest::cpuSlotsUsed(ctl));
    CHECK(cool.tempC == 44 && cool.skinC == -1 && td == 44);
    CHECK(kin::thermalStatus(td, cool.skinC, -1, 0, 0) == "normal");
    CHECK(AutoModeThermalTest::cpuSlotsUsed(ctl) == 20);
    for (int z : {55, 56}) CHECK(nodes.at(zonePath(z, "temp")).opens == 0);

    // Real cores corroborate a hot pair even when the raw values match the trip points.
    zone(26, "cpu-1-1-0", 95); zone(27, "cpu-1-1-1", 95);
    CHECK(ctl.sample().tempC == 95);
    set(zonePath(27, "temp"), "96000\n");
    const auto hot = ctl.sample();
    CHECK(hot.tempC == 96 && hot.skinC == -1 && ctl.thermalDecisionC(hot) == 96);
    CHECK(kin::thermalStatus(ctl.thermalDecisionC(hot), hot.skinC, -1, 0, 0) == "critical");
}

void thermalSources(Logger& logger) {
    {
        Controller f(logger);
        zone(3, "PRIME_HW_TRIP_2", 108);  // mixed casing, no mode, different index and value
        zone(8, "cpu-trip0", 110);
        set(zonePath(8, "mode"), "enabled\n");
        zone(55, "cpu-triple-core", 95);  // not a trip token; mode is not CPU validity
        set(zonePath(55, "mode"), "disabled\n");
        CHECK(f.ctl.sample().tempC == -1);  // isolated cold start: reject only once
        CHECK(f.ctl.sample().tempC == 95 && AutoModeThermalTest::cpuSlotsUsed(f.ctl) == 1);
    }
    {
        Controller f(logger);
        zone(1, "cpu-hw-trip-0", 63);
        CHECK(f.ctl.sample().tempC == -1 && AutoModeThermalTest::cpuSlotsUsed(f.ctl) == 0);
        Config::AutoMode::thermal_path = zonePath(1, "temp").c_str();
        f.ctl.noteConfigApplied();
        CHECK(f.ctl.sample().tempC == 63);  // explicit paths bypass auto-discovery
        Config::AutoMode::thermal_path = "";
        f.ctl.noteConfigApplied();
        CHECK(f.ctl.sample().tempC == -1);
    }
    {
        Controller f(logger);
        zone(5, "skin-msm", 38);
        zone(60, "shell_front", 42);
        zone(64, "shell_frame", 33);
        set(zonePath(64, "mode"), "enabled\n");
        const auto skin = f.ctl.sample();
        std::printf("late enabled frame: skin=%d\n", skin.skinC);
        CHECK(skin.skinC == 33);  // do not blacklist a plausible temperature
        set(zonePath(64, "mode"), "disabled\n");
        CHECK(f.ctl.sample().skinC != 33);  // do not retain a disabled anchor
    }
    {
        Controller f(logger);
        zone(3, "shell_frame", 33);
        set(zonePath(3, "mode"), " DISABLED\r\n");
        zone(4, "shell_frame", 70);  // invalid for the skin gate; must not block fallback
        zone(5, "shell_front", 33);
        set(zonePath(5, "temp"), "33000junk\n");
        zone(127, "shell_back", 48);  // no mode file
        CHECK(f.ctl.sample().skinC == 48);
        set(zonePath(127, "temp"), "0\n");
        CHECK(f.ctl.sample().skinC == -1);
    }
}

constexpr char kBattery[] = "/sys/class/power_supply/battery/capacity";
constexpr char kCurrent[] = "/sys/class/power_supply/battery/current_now";
constexpr char kVoltage[] = "/sys/class/power_supply/battery/voltage_now";
constexpr char kStatus[] = "/sys/class/power_supply/battery/status";
constexpr char kBrightness[] = "/sys/class/backlight/panel0-backlight/brightness";

void overflowAndSlots(Logger& logger) {
    Controller fixture(logger);
    auto& ctl = fixture.ctl;
    for (int i = 0; i < 30; ++i) zone(i, i % 2 ? "cpuss-therm" : "APC-therm", 51);
    zone(56, "shell_frame", 42);
    zone(119, "gold-usr", 68);
    set(zonePath(125, "type"), "prime-unreadable\n");  // Missing temp file must not evict a usable zone.
    zone(126, "PRIME-usr", 77);
    zone(127, "cpu-big-core7-0", 72);
    zone(128, "prime-outside-range", 119);
    set(Soc::kGpuBusy[0], "37\n");
    set(kBattery, "66\n"); set(kCurrent, "1200\n"); set(kVoltage, "4000000\n");
    set(kStatus, "Discharging\n"); set(kBrightness, "150\n");
    set("/proc/loadavg", "1.25 0.50 0.30\n");
    set("/proc/stat", "cpu 10 0 10 20 0\ncpu0 10 0 10 20 0\n");
    set("/proc/pressure/cpu", "some avg10=13.00 avg60=0.00 avg300=0.00 total=1\n");
    set("/sys/devices/system/cpu/cpufreq/policy0/cpuinfo_max_freq", "2000000\n");
    set("/sys/devices/system/cpu/cpufreq/policy0/related_cpus", "0\n");
    set("/sys/devices/system/cpu/cpu0/cpu_capacity", "1024\n");
    set(Soc::kVendorFreqCap, "0:1800000\n");
    set(Soc::kMeasuredFps[0], "91\n");
    char fps[24];
    CHECK(ctl.fasPread(Soc::kMeasuredFps[0], fps, sizeof(fps)) == 3 && std::strcmp(fps, "91\n") == 0);

    const auto a = ctl.sample();
    CHECK(a.tempC == 77 && a.skinC == 42 && a.gpuPct == 37 && a.battPct == 66);
    CHECK(a.currentMa == 1200 && a.powerW == 4 && !a.charging && a.screenOn == 1);
    CHECK(a.load1 == 1.25f && a.cpuPsi == 13 && a.headroom == 90 && a.headroomValid);
    CHECK(AutoModeThermalTest::cpuSlotsUsed(ctl) == 24);
    for (int i = 0; i < 30; ++i) CHECK(nodes.at(zonePath(i, "temp")).opens == (i < 21 ? 2 : i < 24 ? 1 : 0));
    CHECK(nodes.at(zonePath(128, "type")).opens == 0);
    CHECK(AutoModeThermalTest::readSlot(ctl, -1) == 0);
    CHECK(AutoModeThermalTest::readSlot(ctl, 45) == 0);

    set(zonePath(127, "temp"), "91000\n");
    set(Soc::kGpuBusy[0], "55\n"); set(kBattery, "64\n");
    set(kBrightness, "0\n"); set(kStatus, "Charging\n");
    set("/proc/stat", "cpu 15 0 15 30 0\ncpu0 15 0 15 30 0\n");
    const auto b = ctl.sample();
    CHECK(b.tempC == 91 && b.skinC == 42 && b.gpuPct == 55 && b.battPct == 64);
    CHECK(b.charging && b.screenOn == 0 && b.cpuBusy == 50 && b.cpuBusyW == 50);
    CHECK(ctl.fasPread(Soc::kMeasuredFps[0], fps, sizeof(fps)) == 3 && std::strcmp(fps, "91\n") == 0);

    // Switch a live cached controller through explicit nodes, failure, and back to discovery.
    const auto apply = [&ctl](const char* path) {
        Config::AutoMode::thermal_path = path;
        ctl.noteConfigApplied();
    };
    set("/test/override-a", "60000\n");
    set("/test/override-b", "53000\n");
    apply("/test/override-a");
    CHECK(ctl.sample().tempC == 60 && AutoModeThermalTest::cpuSlotsUsed(ctl) == 1);
    apply("/test/override-a");
    CHECK(ctl.sample().tempC == 60 && nodes.at("/test/override-a").opens == 1);
    apply("/test/override-b");
    CHECK(ctl.sample().tempC == 53);
    apply("/test/missing");
    const auto missing = ctl.sample();
    CHECK(missing.tempC == -1 && AutoModeThermalTest::cpuSlotsUsed(ctl) == 0);
    CHECK(missing.battPct == 64 && missing.gpuPct == 55 && missing.skinC == 42 && missing.screenOn == 0);
    CHECK(nodes.at(kBattery).opens == 1 && nodes.at(Soc::kGpuBusy[0]).opens == 2);
    apply("");
    CHECK(ctl.sample().tempC == 91 && AutoModeThermalTest::cpuSlotsUsed(ctl) == 24);
}
}  // namespace

extern "C" int __wrap_open(const char* path, int flags, ...) {
    CHECK((flags & (O_ACCMODE | O_CREAT | O_TRUNC)) == O_RDONLY);
    const auto it = nodes.find(path);
    if (it == nodes.end()) { errno = ENOENT; return -1; }
    ++it->second.opens;
    const int fd = fileno(it->second.file);
    CHECK(lseek(fd, 0, SEEK_SET) == 0);
    return dup(fd);
}
extern "C" DIR* __wrap_opendir(const char*) { errno = ENOENT; return nullptr; }
extern "C" int __wrap_stat(const char*, struct stat*) { errno = ENOENT; return -1; }

int main() {
    Logger logger;
    string_t off("OFF");
    logger.setLogLevel(off);
    Config::Policy::CpuPolicy[0] = 0;
    mtk(logger);
    plk110(logger);
    thermalSources(logger);
    overflowAndSlots(logger);
    std::puts("PASS: MTK/Snapdragon thermal coverage, 24 disjoint slots, override cache invalidation");
}
