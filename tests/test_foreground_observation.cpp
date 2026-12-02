#include "ForegroundObservation.hpp"
#include "Config.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    using kin::ForegroundOrigin;
    using Config::AppProfile::isBlacklisted;
    Config::AppProfile::packageBlacklist[0] = "com.android.launcher*";
    Config::AppProfile::packageBlacklist[1] = "com.ktwo.kin";
    Config::AppProfile::blacklistCount = 2;
    auto ruleFor = [](const std::string& pkg) {
        std::string rule;
        isBlacklisted(pkg.c_str(), &rule);
        return rule;
    };
    int probes = 0;
    auto unexpectedVideo = [&] { ++probes; return std::string("com.example.video"); };
    const auto video = kin::observeForeground("com.example.video", unexpectedVideo, ruleFor);
    CHECK(video.scenePackage() == "com.example.video");
    const auto pushed = kin::observeForeground("com.android.launcher3", unexpectedVideo, ruleFor);
    CHECK(probes == 0);  // 新鲜黑名单优先，不能用 cpuset 中仍活着的旧视频覆盖。
    CHECK(pushed.blacklisted() && pushed.scenePackage().empty());
    CHECK(pushed.package == "com.android.launcher3" && pushed.rule == "com.android.launcher*");
    CHECK(std::strcmp(pushed.source(), "accessibility_blacklist") == 0);
    const auto kernel = kin::observeForeground({}, [] { return std::string("com.android.launcher3"); }, ruleFor);
    CHECK(kernel.blacklisted() && kernel.scenePackage().empty());
    CHECK(std::strcmp(kernel.source(), "top_app_cpuset_blacklist") == 0);
    const auto unknown = kin::observeForeground("null", [] { return std::string(); }, ruleFor);
    CHECK(unknown.origin == ForegroundOrigin::Unknown && !unknown.blacklisted() && unknown.scenePackage().empty());

    kin::BlacklistNotice notice;
    CHECK(!notice.observe(video));
    CHECK(notice.observe(pushed));
    CHECK(!notice.observe(pushed));
    CHECK(!notice.observe(unknown));       // 缺测不能把重复心跳变成新命中。
    CHECK(!notice.observe(pushed));
    CHECK(notice.observe(kernel));        // 来源改变，应可诊断。
    CHECK(!notice.observe(kernel));
    CHECK(!notice.observe(video));
    CHECK(notice.observe(kernel));        // 离开后再次命中要重新提示。
    Config::AppProfile::packageBlacklist[0] = "com.android.launcher?";
    CHECK(notice.observe(kin::observeForeground({}, [] { return std::string("com.android.launcher3"); }, ruleFor)));
    CHECK(!isBlacklisted("com.tencent.mm"));

    // 和守护共用核心计划：视频关两个核，黑名单/缺测恢复；临界功率仍能单独停泊。
    using namespace Config::AutoMode;
    app_policy_enable = app_policy_core_enable = true;
    Config::Policy::CpuPolicy[0] = 0;
    Config::Policy::CpuPolicy[1] = 6;
    catPolicyTable[2].cores[0] = catPolicyTable[2].cores[6] = catPolicyTable[2].cores[7] = 0;
    const auto category = [](const kin::ForegroundObservation& fg) {
        return fg.scenePackage() == "com.example.video" ? 2 : -1;
    };
    const std::array<int, Config::kCoreCount> videoCores{1,1,1,1,1,1,0,0};
    const std::array<int, Config::kCoreCount> fullCores{1,1,1,1,1,1,1,1};
    CHECK(corePlan(category(video), false) == videoCores);
    CHECK(corePlan(category(pushed), false) == fullCores);
    CHECK(corePlan(category(kernel), false) == fullCores);
    CHECK(corePlan(category(unknown), false) == fullCores);
    CHECK(corePlan(category(pushed), true) == videoCores);
    // 黑名单只切回全局，不把全核上线语义带进 powersave；核心计划以当前全局类别策略为准。
    CHECK(corePlan(category(pushed), false) == fullCores);
    app_policy_core_enable = false;
    CHECK(corePlan(category(video), false) == fullCores);
    CHECK(corePlan(category(pushed), true) == videoCores);

    kin::TopAppCandidates candidates;
    candidates.add("/system/bin/surfaceflinger");
    candidates.add("system_server");
    candidates.add("com.iflytek.inputmethod");
    candidates.add("com.oplus.ttsaccessibilityengine:tts");
    candidates.add("com.google.android.webview:sandboxed_process0:org.chromium.Service:0");
    CHECK(candidates.package().empty() && !candidates.ambiguous());
    candidates.add("com.example.video     ");
    candidates.add("com.example.video:renderer");
    CHECK(candidates.package() == "com.example.video");
    candidates.add("com.android.launcher3");
    CHECK(candidates.package().empty() && candidates.ambiguous());  // 多候选时不沿用仍在组内的旧视频。

#if defined(__linux__)
    char temp[] = "/tmp/kin-fg-observation-XXXXXX";
    const int fd = mkstemp(temp);
    CHECK(fd >= 0);
    const char body[] = "com.example.video\n";
    const timespec stamp[] = {{1234567890, 456000000}, {1234567890, 456000000}};
    const bool written = write(fd, body, sizeof(body) - 1) == static_cast<ssize_t>(sizeof(body) - 1)
        && futimens(fd, stamp) == 0;
    close(fd);
    const auto mtime = 1234567890456LL;
    const auto justFresh = kin::readFreshForegroundPush(temp, mtime + kin::kForegroundPushTtlMs - 1);
    const auto expired = kin::readFreshForegroundPush(temp, mtime + kin::kForegroundPushTtlMs);
    const auto fromFuture = kin::readFreshForegroundPush(temp, mtime - 1001);
    unlink(temp);
    CHECK(written && justFresh == "com.example.video");
    CHECK(expired.empty() && fromFuture.empty());
    CHECK(kin::observeForeground(expired, [] { return std::string(); }, ruleFor).scenePackage().empty());
#endif
    std::puts("PASS: foreground freshness, confirmed blacklist, no previous scene, ambiguity and log deduplication");
}
