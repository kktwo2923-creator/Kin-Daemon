#include "OifaceRestore.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static std::string fixture(const char* name) {
    const char* candidates[] = {
        "tests/fixtures/oiface/",
        "../tests/fixtures/oiface/",
        "../../tests/fixtures/oiface/",
    };
    for (const char* dir : candidates) {
        std::string p = std::string(dir) + name;
        if (access(p.c_str(), R_OK) == 0) return p;
    }
    return std::string("tests/fixtures/oiface/") + name;
}

static int expect_orig_file(const char* name, const char* expected) {
    auto got = kin::readOifaceOrigFromPath(fixture(name).c_str());
    CHECK(got.has_value());
    CHECK(*got == expected);
    return 0;
}

static int expect_orig_missing(const char* name) {
    auto got = kin::readOifaceOrigFromPath(fixture(name).c_str());
    CHECK(!got.has_value());
    return 0;
}

static bool no_ops(const kin::OifacePlan& p) {
    return !p.do_setprop && !p.start_now;
}

int main() {
    using kin::OifaceAction;
    using kin::OifaceServiceState;
    using kin::decideOifaceRestore;
    using kin::parseOifaceOrig;
    using kin::shouldStartAfterReread;

    // AC-1: 原值 2 / 1
    if (expect_orig_file("orig-2.prop", "2")) return 1;
    if (expect_orig_file("orig-1.prop", "1")) return 1;

    // AC-1: 缺文件
    auto missing = kin::readOifaceOrigFromPath("/tmp/kin-oiface-restore-no-such-file-409e1b.prop");
    CHECK(!missing.has_value());

    // AC-1: 无键、空值、非数字
    if (expect_orig_missing("no-key.prop")) return 1;
    if (expect_orig_missing("empty-value.prop")) return 1;
    if (expect_orig_missing("non-digit.prop")) return 1;

    // AC-1: 多行只取首个（1 在 2 之前）
    if (expect_orig_file("multi-first-wins.prop", "1")) return 1;

    // 行首空格不匹配，取后续首个严格行首键
    if (expect_orig_file("first-spaced-second-valid.prop", "2")) return 1;

    // 解析口径：等号后只留数字；空格等号不匹配
    CHECK(parseOifaceOrig("persist.sys.oiface.enable=2abc\n").value() == "2");
    CHECK(parseOifaceOrig("persist.sys.oiface.enable= 2\n").value() == "2");
    CHECK(!parseOifaceOrig("persist.sys.oiface.enable = 2\n").has_value());
    CHECK(parseOifaceOrig("persist.sys.oiface.enable=0\n").value() == "0");
    CHECK(parseOifaceOrig("persist.sys.oiface.enable=02\n").value() == "02");

    // 非法原值：决策 HOLD，零操作，不回退 1/2
    {
        auto p = decideOifaceRestore(std::nullopt, true, "0", OifaceServiceState::Stopped);
        CHECK(p.action == OifaceAction::HoldInvalidOrig);
        CHECK(p.hold);
        CHECK(no_ops(p));
        CHECK(!p.reread_then_maybe_start);
    }
    {
        auto p = decideOifaceRestore(std::string{}, true, "2", OifaceServiceState::Running);
        CHECK(p.action == OifaceAction::HoldInvalidOrig);
        CHECK(p.hold);
        CHECK(no_ops(p));
    }

    // AC-2: cur==orig+running（原值 2 与 1）
    {
        auto p = decideOifaceRestore(std::string{"2"}, true, "2", OifaceServiceState::Running);
        CHECK(p.action == OifaceAction::SkipAlreadyOk);
        CHECK(!p.hold);
        CHECK(no_ops(p));
        CHECK(p.orig == "2");
    }
    {
        auto p = decideOifaceRestore(std::string{"1"}, true, "1", OifaceServiceState::Running);
        CHECK(p.action == OifaceAction::SkipAlreadyOk);
        CHECK(no_ops(p));
        CHECK(p.orig == "1");
    }

    // AC-2/AC-3: cur==orig 且服务未知：零操作
    {
        auto p = decideOifaceRestore(std::string{"2"}, true, "2", OifaceServiceState::Unknown);
        CHECK(p.action == OifaceAction::SkipServiceUnknown);
        CHECK(no_ops(p));
    }

    // AC-3: cur!=orig 且服务已开：只 setprop，不 start（写后再回读，已开仍不 start）
    {
        auto p = decideOifaceRestore(std::string{"2"}, true, "1", OifaceServiceState::Running);
        CHECK(p.action == OifaceAction::WriteOrig);
        CHECK(p.do_setprop);
        CHECK(!p.start_now);
        CHECK(p.reread_then_maybe_start);
        CHECK(p.orig == "2");
        CHECK(!shouldStartAfterReread(OifaceServiceState::Running));
        CHECK(!shouldStartAfterReread(OifaceServiceState::Unknown));
    }

    // AC-3: cur!=orig 且确认停止：setprop，回读仍停才 start 一次
    {
        auto p = decideOifaceRestore(std::string{"2"}, true, "0", OifaceServiceState::Stopped);
        CHECK(p.action == OifaceAction::WriteOrig);
        CHECK(p.do_setprop);
        CHECK(!p.start_now);
        CHECK(p.reread_then_maybe_start);
        CHECK(shouldStartAfterReread(OifaceServiceState::Stopped));
        CHECK(!shouldStartAfterReread(OifaceServiceState::Running));
    }

    // AC-3: cur==orig 且确认停止：不 setprop，start 一次
    {
        auto p = decideOifaceRestore(std::string{"2"}, true, "2", OifaceServiceState::Stopped);
        CHECK(p.action == OifaceAction::StartOnce);
        CHECK(!p.do_setprop);
        CHECK(p.start_now);
        CHECK(!p.reread_then_maybe_start);
        CHECK(p.orig == "2");
    }
    {
        auto p = decideOifaceRestore(std::string{"1"}, true, "1", OifaceServiceState::Stopped);
        CHECK(p.action == OifaceAction::StartOnce);
        CHECK(!p.do_setprop);
        CHECK(p.start_now);
    }

    // AC-3: 属性未知，零操作 HOLD（即使服务看起来在跑或已停）
    {
        auto p = decideOifaceRestore(std::string{"2"}, false, "2", OifaceServiceState::Running);
        CHECK(p.action == OifaceAction::HoldPropUnknown);
        CHECK(p.hold);
        CHECK(no_ops(p));
        CHECK(!p.reread_then_maybe_start);
    }
    {
        auto p = decideOifaceRestore(std::string{"2"}, false, "", OifaceServiceState::Stopped);
        CHECK(p.action == OifaceAction::HoldPropUnknown);
        CHECK(p.hold);
        CHECK(no_ops(p));
    }

    // 服务分类：running / pidof / stopped / unknown
    CHECK(kin::classifyOifaceService(true, "running", true, false) == OifaceServiceState::Running);
    CHECK(kin::classifyOifaceService(true, "stopped", true, true) == OifaceServiceState::Running);
    CHECK(kin::classifyOifaceService(false, "", true, true) == OifaceServiceState::Running);
    CHECK(kin::classifyOifaceService(true, "stopped", true, false) == OifaceServiceState::Stopped);
    CHECK(kin::classifyOifaceService(true, "", true, false) == OifaceServiceState::Stopped);
    CHECK(kin::classifyOifaceService(true, "stopped", false, false) == OifaceServiceState::Unknown);
    CHECK(kin::classifyOifaceService(false, "", true, false) == OifaceServiceState::Unknown);
    CHECK(kin::classifyOifaceService(true, "stopping", true, false) == OifaceServiceState::Unknown);

    CHECK(kin::isPureDigits("2"));
    CHECK(kin::isPureDigits("1"));
    CHECK(kin::isPureDigits("02"));
    CHECK(!kin::isPureDigits(""));
    CHECK(!kin::isPureDigits("2a"));
    CHECK(!kin::isPureDigits(" 2"));
    {
        auto cmd = kin::makeOifaceSetpropCmd("2");
        CHECK(cmd.has_value());
        CHECK(*cmd == "timeout -k 1 1 setprop persist.sys.oiface.enable 2");
        CHECK(!kin::makeOifaceSetpropCmd("2;reboot").has_value());
        CHECK(!kin::makeOifaceSetpropCmd("").has_value());
    }

    CHECK(kin::trimCopy("  2\n") == "2");
    CHECK(kin::trimCopy("\t1  ") == "1");

    std::puts("PASS kin_test_oiface_restore");
    return 0;
}
