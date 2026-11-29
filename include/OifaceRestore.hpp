#pragma once

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace kin {

// 从 /system_ext/etc/build.prop 取首个行首 persist.sys.oiface.enable= 后的十进制数字原值，
// 再按当前属性/服务态决定是否 setprop / start。不得把某机原值写死为开启目标。

inline constexpr const char* kOifaceBuildPropPath = "/system_ext/etc/build.prop";
inline constexpr const char* kOifaceEnableProp = "persist.sys.oiface.enable";
inline constexpr std::string_view kOifaceEnablePrefix = "persist.sys.oiface.enable=";

enum class OifaceServiceState {
    Running,
    Stopped,
    Unknown,
};

enum class OifaceAction {
    HoldInvalidOrig,
    HoldPropUnknown,
    SkipAlreadyOk,
    SkipServiceUnknown,
    StartOnce,
    WriteOrig,
};

struct OifacePlan {
    OifaceAction action = OifaceAction::HoldInvalidOrig;
    bool do_setprop = false;
    bool start_now = false;              // cur==orig 且确认停止：仅 start 一次
    bool reread_then_maybe_start = false; // 写回后回读，仍确认停止才 start
    bool hold = false;
    std::string orig;
};

inline std::string trimCopy(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

inline bool isPureDigits(std::string_view s) {
    if (s.empty()) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// 与参考脚本口径一致：grep -m1 "^persist.sys.oiface.enable=" | cut -d= -f2 | tr -cd '0-9'
inline std::optional<std::string> parseOifaceOrig(std::string_view text) {
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        size_t nl = text.find('\n', i);
        if (nl == std::string_view::npos) nl = n;
        std::string_view line = text.substr(i, nl - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with(kOifaceEnablePrefix)) {
            std::string digits;
            const auto val = line.substr(kOifaceEnablePrefix.size());
            digits.reserve(val.size());
            for (unsigned char c : val) {
                if (std::isdigit(c)) digits.push_back(static_cast<char>(c));
            }
            if (digits.empty()) return std::nullopt;
            return digits;
        }
        if (nl == n) break;
        i = nl + 1;
    }
    return std::nullopt;
}

inline std::optional<std::string> readOifaceOrigFromPath(const char* path) {
    if (!path || !path[0]) return std::nullopt;
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in) return std::nullopt;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in && !in.eof()) return std::nullopt;
    return parseOifaceOrig(text);
}

// init.svc 命令失败/超时 → initSvcOk=false；pidof 失败/超时 → pidofOk=false。
// pidof 有进程或 init.svc==running 视为已开；stopped 或空且 pidof 确认无进程视为确认停止。
// 未知不得当成关闭。
inline OifaceServiceState classifyOifaceService(bool initSvcOk, std::string_view initSvcTrimmed,
                                                bool pidofOk, bool pidAlive) {
    if (pidofOk && pidAlive) return OifaceServiceState::Running;
    if (initSvcOk && initSvcTrimmed == "running") return OifaceServiceState::Running;
    if (!pidofOk) return OifaceServiceState::Unknown;
    if (!initSvcOk) return OifaceServiceState::Unknown;
    if (initSvcTrimmed == "stopped" || initSvcTrimmed.empty()) return OifaceServiceState::Stopped;
    return OifaceServiceState::Unknown;
}

inline OifacePlan decideOifaceRestore(const std::optional<std::string>& orig, bool propKnown,
                                      std::string_view curTrimmed, OifaceServiceState svc) {
    OifacePlan p;
    if (!orig.has_value() || !isPureDigits(*orig)) {
        p.action = OifaceAction::HoldInvalidOrig;
        p.hold = true;
        return p;
    }
    p.orig = *orig;
    if (!propKnown) {
        p.action = OifaceAction::HoldPropUnknown;
        p.hold = true;
        return p;
    }
    if (curTrimmed == p.orig) {
        if (svc == OifaceServiceState::Running) {
            p.action = OifaceAction::SkipAlreadyOk;
            return p;
        }
        if (svc == OifaceServiceState::Unknown) {
            p.action = OifaceAction::SkipServiceUnknown;
            return p;
        }
        p.action = OifaceAction::StartOnce;
        p.start_now = true;
        return p;
    }
    p.action = OifaceAction::WriteOrig;
    p.do_setprop = true;
    p.reread_then_maybe_start = true;
    return p;
}

inline bool shouldStartAfterReread(OifaceServiceState after) {
    return after == OifaceServiceState::Stopped;
}

// 拼进 shell 前必须已是纯数字，防止命令注入。不得在源码里写死开启值 1 或 2。
inline std::optional<std::string> makeOifaceSetpropCmd(std::string_view orig) {
    if (!isPureDigits(orig)) return std::nullopt;
    std::string cmd = "timeout -k 1 1 setprop ";
    cmd += kOifaceEnableProp;
    cmd += ' ';
    cmd.append(orig.data(), orig.size());
    return cmd;
}

}  // namespace kin
