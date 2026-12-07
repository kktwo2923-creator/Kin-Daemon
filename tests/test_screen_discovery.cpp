// Exercise AutoModeCtl::screenState() with file-backed fake nodes, never real sysfs.
#include "AutoMode.hpp"

namespace {
FILE* brightnessNode;
FILE* dpmsNode;
const char* brightnessPath;
long long nowMs = 10000;
int rescans = 0;

bool setValue(FILE* node, const char* value) {
    const int fd = fileno(node);
    const auto len = std::strlen(value);
    return ftruncate(fd, 0) == 0 && pwrite(fd, value, len, 0) == static_cast<ssize_t>(len);
}

int openNode(FILE* node) {
    const int fd = fileno(node);
    return lseek(fd, 0, SEEK_SET) == 0 ? dup(fd) : -1;
}

#define CHECK(check) do { if (!(check)) { std::fprintf(stderr, "line %d: %s (scans=%d)\n", __LINE__, #check, rescans); return 1; } } while (0)

int noBacklight(Logger& logger) {
    AutoModeCtl ctl(logger);
    CHECK(setValue(dpmsNode, "On\n"));
    CHECK(ctl.screenState() == 1 && rescans == 1);
    CHECK(setValue(dpmsNode, "Off\n"));
    for (int i = 0; i < 25; ++i) {
        CHECK(ctl.screenState() == 0);  // Fallback state must be fresh even during backoff.
    }
    CHECK(rescans == 1);  // A missing backlight must not rescan once per caller.
    brightnessPath = "/sys/class/backlight/panel0-backlight/brightness";
    CHECK(setValue(brightnessNode, "120\n"));
    nowMs += 1999;
    CHECK(ctl.screenState() == 0 && rescans == 1);
    ++nowMs;
    CHECK(ctl.screenState() == 1 && rescans == 2);  // Pick up the new panel at the retry boundary.
    CHECK(setValue(brightnessNode, "0\n"));
    CHECK(ctl.screenState() == 0 && rescans == 2);  // Healthy brightness is not cached.
    // Exercise the descriptor error/close path before the fixture goes away.
    CHECK(setValue(brightnessNode, ""));
    CHECK(ctl.screenState() == 0);
    return 0;
}

int replacedBacklight(Logger& logger) {
    AutoModeCtl ctl(logger);
    rescans = 0;
    brightnessPath = "/sys/class/backlight/panel0-backlight/brightness";
    CHECK(setValue(brightnessNode, "200\n"));
    CHECK(setValue(dpmsNode, "Off\n"));
    CHECK(ctl.screenState() == 1 && rescans == 1);
    // Old descriptor still returns bytes, but no usable brightness. Use DPMS this time.
    CHECK(setValue(brightnessNode, "-1\n"));
    CHECK(ctl.screenState() == 0);
    // The next discovered path is different, so slot 15 must not read the old descriptor.
    brightnessPath = "/sys/class/backlight/panel1-backlight/brightness";
    FILE* oldNode = brightnessNode;
    brightnessNode = std::tmpfile();
    CHECK(brightnessNode && setValue(brightnessNode, "150\n"));
    std::fclose(oldNode);
    nowMs += 2000;
    CHECK(ctl.screenState() == 1 && rescans == 2);
    CHECK(setValue(brightnessNode, ""));
    CHECK(ctl.screenState() == 0);
    return 0;
}
}  // namespace

extern "C" int __wrap_open(const char* path, int, ...) {
    if (brightnessPath && std::strcmp(path, brightnessPath) == 0) return openNode(brightnessNode);
    if (std::strcmp(path, "/sys/class/drm/card0-DSI-1/dpms") == 0) return openNode(dpmsNode);
    errno = ENOENT;
    return -1;
}

extern "C" DIR* __wrap_opendir(const char* path) {
    if (std::strcmp(path, "/sys/class/backlight") == 0) ++rescans;
    errno = ENOENT;
    return nullptr;
}

extern "C" int __real_clock_gettime(clockid_t, timespec*);
extern "C" int __wrap_clock_gettime(clockid_t clock, timespec* ts) {
    if (clock != CLOCK_MONOTONIC) return __real_clock_gettime(clock, ts);
    ts->tv_sec = nowMs / 1000;
    ts->tv_nsec = nowMs % 1000 * 1000000;
    return 0;
}

int main() {
    brightnessNode = std::tmpfile();
    dpmsNode = std::tmpfile();
    CHECK(brightnessNode && dpmsNode);
    Logger logger;
    string_t logLevel("OFF");
    logger.setLogLevel(logLevel);
    const int absent = noBacklight(logger);
    const int replaced = replacedBacklight(logger);
    if (brightnessNode) std::fclose(brightnessNode);
    std::fclose(dpmsNode);
    if (absent || replaced) return 1;
    std::puts("PASS: screen fallback stays fresh, discovery is throttled, and replacements recover");
}
