#pragma once

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include "PackageName.hpp"

namespace kin {

enum class ForegroundOrigin { Unknown, ScreenOff, Accessibility, TopAppCpuset };

struct ForegroundObservation {
    // 原始包名保留给日志；命中黑名单时不提供场景包名。
    std::string package;
    std::string rule;
    ForegroundOrigin origin = ForegroundOrigin::Unknown;

    bool blacklisted() const { return !rule.empty(); }
    std::string_view scenePackage() const {
        return blacklisted() ? std::string_view{} : std::string_view(package);
    }
    const char* source() const {
        switch (origin) {
            case ForegroundOrigin::Accessibility:
                return blacklisted() ? "accessibility_blacklist" : "accessibility";
            case ForegroundOrigin::TopAppCpuset:
                return blacklisted() ? "top_app_cpuset_blacklist" : "top_app_cpuset";
            case ForegroundOrigin::ScreenOff: return "screen_off";
            default: return "unknown";
        }
    }
    bool operator==(const ForegroundObservation&) const = default;
};

inline bool hasForegroundPackage(std::string_view pkg) {
    return pkg != "null" && validPackageName(pkg);
}

// top-app 是调度组，不是窗口焦点：剔除常驻辅助进程后，仅接受唯一的包。
// 不按 PID 顺序猜，也不跳过桌面来捞仍留在组里的旧应用。
class TopAppCandidates {
public:
    void add(std::string_view process) {
        const auto end = process.find_last_not_of(" \t\r\n");
        if (end == process.npos) return;
        process = process.substr(0, end + 1);
        const auto colon = process.find(':');
        const auto pkg = process.substr(0, colon);
        if (!hasForegroundPackage(pkg) || pkg.find('.') == pkg.npos) return;
        if (process.find(":sandboxed_process") != process.npos ||
            process.find(":privileged_process") != process.npos ||
            pkg == "com.oplus.ttsaccessibilityengine" ||
            pkg == "com.android.systemui" || pkg == "com.oplus.systemui" ||
            pkg == "com.coloros.systemui" || pkg == "com.oplus.keyboard" ||
            pkg == "com.tencent.qqpinyin" || pkg.starts_with("com.baidu.input") ||
            pkg.find(".inputmethod") != pkg.npos) return;
        if (package_.empty()) package_ = pkg;
        else if (package_ != pkg) ambiguous_ = true;
    }
    bool ambiguous() const { return ambiguous_; }
    std::string package() const { return ambiguous_ ? std::string{} : package_; }
private:
    std::string package_;
    bool ambiguous_ = false;
};

inline constexpr int kForegroundPollMs = 500;
inline constexpr int kForegroundEventMinMs = 50;

// 每次只使用这一轮的观测。已确认的黑名单不是缺测，不能被 cpuset 或活着的旧进程覆盖。
template<class ReadCpuset, class RuleFor>
ForegroundObservation observeForeground(std::string pushed, ReadCpuset cpuset, RuleFor ruleFor) {
    if (hasForegroundPackage(pushed)) {
        auto rule = ruleFor(pushed);
        return {std::move(pushed), std::move(rule), ForegroundOrigin::Accessibility};
    }
    auto pkg = cpuset();
    if (!hasForegroundPackage(pkg)) return {};
    auto rule = ruleFor(pkg);
    return {std::move(pkg), std::move(rule), ForegroundOrigin::TopAppCpuset};
}

// 去重基于原始包名、首条规则、来源；缺测/息屏不算确认离开当前包。
class BlacklistNotice {
public:
    bool observe(const ForegroundObservation& fg) {
        if (!fg.blacklisted()) {
            if (!fg.package.empty()) reset();
            return false;
        }
        if (last_ == fg) return false;
        last_ = fg;
        return true;
    }
    void reset() { last_ = {}; }
private:
    ForegroundObservation last_;
};

inline constexpr long long kForegroundPushTtlMs = 15'000;  // 兼容旧版 10s、新版 2s 心跳

// 推送使用 tmp + rename。时间戳和内容必须来自同一个 fd；读旧文件不应给它续期。
#if defined(__linux__)
inline std::string readFreshForegroundPush(const char* path, long long wallMs, long long* ageMs = nullptr) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 256) {
        close(fd);
        return {};
    }
    const auto modified = static_cast<long long>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
    // 允许轻微时钟回拨，但不接受明显位于未来的时间戳。
    const auto age = wallMs - modified;
    if (age < -1000 || age >= kForegroundPushTtlMs) {
        close(fd);
        return {};
    }
    char buf[257];
    ssize_t n;
    do { n = read(fd, buf, sizeof(buf)); } while (n < 0 && errno == EINTR);
    close(fd);
    if (n != st.st_size) return {};
    std::string_view pkg(buf, static_cast<size_t>(n));
    const auto end = pkg.find_last_not_of("\r\n \t");
    if (end == pkg.npos) return {};
    pkg = pkg.substr(0, end + 1);
    if (!hasForegroundPackage(pkg)) return {};
    if (ageMs) *ageMs = age;
    return std::string(pkg);
}
#endif

}  // namespace kin
