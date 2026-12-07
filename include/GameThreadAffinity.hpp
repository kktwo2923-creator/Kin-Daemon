#pragma once

#include "ForegroundObservation.hpp"
#include <algorithm>
#include <bitset>
#include <charconv>
#include <cstdint>
#include <optional>
#include <sched.h>
#include <vector>
#include <dirent.h>

namespace kin {

inline std::string_view affinityTrim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

struct GameAffinityConfig {
    bool enabled = false;
    std::vector<std::string> games, blacklist;
    bool operator==(const GameAffinityConfig&) const = default;

    static std::vector<std::string> packages(std::string_view csv) {
        std::vector<std::string> out;
        if (csv.size() > 64 * 1024) return out;
        while (!csv.empty()) {
            const auto comma = csv.find(',');
            const auto pkg = affinityTrim(csv.substr(0, comma));
            if (hasForegroundPackage(pkg) && pkg.find('.') != pkg.npos) out.emplace_back(pkg);
            if (comma == csv.npos) break;
            csv.remove_prefix(comma + 1);
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    bool selects(std::string_view pkg) const {
        return enabled && std::find(games.begin(), games.end(), pkg) != games.end() &&
               std::find(blacklist.begin(), blacklist.end(), pkg) == blacklist.end();
    }
};

using AffinityMask = std::bitset<CPU_SETSIZE>;
struct AffinityProcess {
    int pid;
    std::uint64_t start;
    std::string package;
    bool operator==(const AffinityProcess&) const = default;
};
struct AffinityThread {
    int tid;
    std::uint64_t start;
    bool operator==(const AffinityThread&) const = default;
};

enum class AffinityRestore { Finished, Retry };

// One serialized foreground observer, with an injectable proc/syscall boundary for host tests.
class GameThreadAffinity {
public:
    template<class Io>
    void configure(Io& io, GameAffinityConfig config) {
        stop(io);
        config_ = std::move(config);
    }

    template<class Io>
    void stop(Io& io) {
        if (process_) {
            std::erase_if(records_, [&](const auto& r) {
                return !r.owned || io.restore(*process_, r.thread, r.installed, r.before) == AffinityRestore::Finished;
            });
        }
        releasing_ = !records_.empty();
        if (!releasing_) process_.reset();
        nextScanMs_ = 0;
    }

    bool pendingRestore() const { return releasing_; }

    template<class Io>
    void update(Io& io, int screen, const ForegroundObservation& fg, bool freshFocus, long long nowMs) {
        // Retry on the next existing observation, without taking a new ownership lease
        // until the previous lease is fully relinquished.
        if (releasing_) {
            stop(io);
            return;
        }
        if (screen != 1 || fg.origin != ForegroundOrigin::Accessibility || !freshFocus ||
            fg.blacklisted() || !config_.selects(fg.package)) {
            stop(io);
            return;
        }
        auto current = io.foregroundProcess(fg.package);
        if (!current || current != process_) {
            stop(io);
            if (releasing_ || !current) return;
            process_ = std::move(current);
        }
        if (nowMs < nextScanMs_) return;
        nextScanMs_ = nowMs + 2000;
        const auto fast = io.performanceCpus();
        if (!fast) {
            stop(io);
            return;
        }
        for (const auto& thread : io.renderThreads(*process_)) {
            if (records_.size() >= kMaxThreads) break;
            // A given incarnation is attempted at most once in a session, even if an external
            // owner replaces our mask or the kernel refuses it. Never fight the system.
            if (std::any_of(records_.begin(), records_.end(), [&](const auto& r) { return r.thread == thread; })) continue;
            const auto before = io.getAffinity(*process_, thread);
            if (!before) continue;
            const auto narrowed = *before & *fast;
            if (narrowed.count() < 2 || narrowed == *before) continue;
            auto& r = records_.emplace_back(Record{thread, *before, narrowed, false});
            if (io.setAffinity(*process_, thread, *before, narrowed)) {
                // A different readback may reflect cpuset/hotplug or a competing owner.
                const auto readback = io.getAffinity(*process_, thread);
                r.owned = !readback || *readback == narrowed;
            }
        }
    }

    static constexpr std::size_t kMaxThreads = 12;

private:
    struct Record {
        AffinityThread thread;
        AffinityMask before, installed;
        bool owned;
    };
    GameAffinityConfig config_;
    std::optional<AffinityProcess> process_;
    std::vector<Record> records_;
    long long nextScanMs_ = 0;
    bool releasing_ = false;
};

inline std::optional<AffinityMask> affinityCpuList(std::string_view list) {
    AffinityMask cpus;
    list = affinityTrim(list);
    while (!list.empty()) {
        int low = 0, high = 0;
        const auto end = list.data() + list.size();
        auto [p, error] = std::from_chars(list.data(), end, low);
        if (error != std::errc{} || low < 0 || low >= CPU_SETSIZE) return {};
        high = low;
        if (p != end && *p == '-') {
            auto [q, e] = std::from_chars(p + 1, end, high);
            if (e != std::errc{} || high < low || high >= CPU_SETSIZE) return {};
            p = q;
        }
        for (int i = low; i <= high; ++i) cpus.set(i);
        if (p == end) break;
        if (*p != ',' || p + 1 == end) return {};
        list.remove_prefix(static_cast<std::size_t>(p + 1 - list.data()));
    }
    return cpus.any() ? std::optional(cpus) : std::nullopt;
}

inline std::optional<std::uint64_t> affinityStartTime(std::string_view stat) {
    // comm (field 2) may contain spaces, embedded ')' or line breaks.
    const auto close = stat.rfind(')');
    if (close == stat.npos || close + 2 >= stat.size() || stat[close + 1] != ' ') return {};
    stat.remove_prefix(close + 2);
    for (int field = 3; field < 22; ++field) {
        const auto delim = stat.find(' ');
        if (delim == stat.npos || delim == 0) return {};
        stat.remove_prefix(delim + 1);
    }
    auto token = stat.substr(0, stat.find(' '));
    std::uint64_t start = 0;
    const auto [p, e] = std::from_chars(token.data(), token.data() + token.size(), start);
    if (e != std::errc{} || p != token.data() + token.size() || start == 0) return {};
    return start;
}

inline bool affinityRenderThread(std::string_view name) {
    // Exact Linux comm names, including the 15-character truncation of Android/Unity names.
    return name == "RenderThread" || name == "UnityGfxDeviceW" || name == "UnityMain" ||
           name == "GameThread" || name == "RenderingThread" || name == "RHIThread";
}

class LinuxGameAffinity {
    enum class Identity { Same, Gone, Unknown };

    static std::string readSmall(const std::string& path, std::size_t limit = 4096) {
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) return {};
        std::string bytes(limit, '\0');
        std::size_t used = 0;
        while (used < limit) {
            const auto n = read(fd, bytes.data() + used, limit - used);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                if (n < 0) used = 0;
                break;
            }
            used += static_cast<std::size_t>(n);
        }
        close(fd);
        if (used == limit) return {};  // Fail closed on truncation.
        bytes.resize(used);
        return bytes;
    }

    static std::string proc(int pid) { return "/proc/" + std::to_string(pid); }
    static std::string cmdline(int pid) {
        auto cmd = readSmall(proc(pid) + "/cmdline", 4096);
        const auto nul = cmd.find('\0');
        if (nul == cmd.npos) return {};
        cmd.resize(nul);
        return cmd;
    }
    static bool sameProcess(const AffinityProcess& p) {
        return affinityStartTime(readSmall(proc(p.pid) + "/stat")) == p.start && cmdline(p.pid) == p.package;
    }
    static Identity threadIdentity(const AffinityProcess& p, const AffinityThread& t) {
        const auto leader = affinityStartTime(readSmall(proc(p.pid) + "/stat"));
        if (leader && *leader != p.start) return Identity::Gone;
        const auto thread = affinityStartTime(readSmall(proc(p.pid) + "/task/" +
            std::to_string(t.tid) + "/stat"));
        if (!thread) {
            // A TID can be reused by another process; its /proc/<tid> still exists.
            const auto other = affinityStartTime(readSmall(proc(t.tid) + "/stat"));
            return other && *other != t.start ? Identity::Gone : Identity::Unknown;
        }
        if (*thread != t.start) return Identity::Gone;
        const auto cmd = cmdline(p.pid);
        if (!cmd.empty() && cmd != p.package) return Identity::Gone;
        return leader && cmd == p.package ? Identity::Same : Identity::Unknown;
    }
    static std::optional<AffinityMask> readMask(int tid, int* error = nullptr) {
        cpu_set_t native{};
        if (error) *error = 0;
        if (sched_getaffinity(tid, sizeof(native), &native) != 0) {
            if (error) *error = errno;
            return {};
        }
        AffinityMask result;
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) if (CPU_ISSET(cpu, &native)) result.set(cpu);
        return result.any() ? std::optional(result) : std::nullopt;
    }

public:
    std::optional<AffinityProcess> foregroundProcess(std::string_view pkg) const {
        // No /proc process sweep, no service/suffix processes, no fallback to a stale PID.
        std::string_view list;
        const auto pids = readSmall("/dev/cpuset/top-app/cgroup.procs", 8192);
        list = pids;
        TopAppCandidates top;
        std::optional<AffinityProcess> found;
        int seen = 0;
        while (!list.empty()) {
            const auto nl = list.find('\n');
            if (nl == list.npos || ++seen > 128) return {};
            const auto line = list.substr(0, nl);
            list.remove_prefix(nl + 1);
            int pid = 0;
            const auto [p, ec] = std::from_chars(line.data(), line.data() + line.size(), pid);
            if (ec != std::errc{} || p != line.data() + line.size() || pid <= 1) return {};
            const auto cmd = cmdline(pid);
            if (cmd.empty()) return {};
            top.add(cmd);
            if (top.ambiguous()) return {};
            if (cmd != pkg) continue;
            if (found) return {};
            const auto start = affinityStartTime(readSmall(proc(pid) + "/stat"));
            if (!start) return {};
            found = AffinityProcess{pid, *start, cmd};
        }
        return top.package() == pkg && found && sameProcess(*found) ? found : std::nullopt;
    }

    std::vector<AffinityThread> renderThreads(const AffinityProcess& p) const {
        std::vector<AffinityThread> result;
        const auto root = proc(p.pid) + "/task";
        auto* tasks = opendir(root.c_str());
        if (!tasks) return result;
        int seen = 0;
        for (auto* entry = readdir(tasks); entry && ++seen <= 512 &&
             result.size() < GameThreadAffinity::kMaxThreads; entry = readdir(tasks)) {
            std::string_view name(entry->d_name);
            int tid = 0;
            const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), tid);
            if (ec != std::errc{} || end != name.data() + name.size() || tid <= 1 || tid == p.pid) continue;
            const auto task = root + "/" + std::string(name);
            if (!affinityRenderThread(affinityTrim(readSmall(task + "/comm", 64)))) continue;
            const auto start = affinityStartTime(readSmall(task + "/stat"));
            if (start) {
                result.push_back({tid, *start});
            }
        }
        closedir(tasks);
        return result;
    }

    std::optional<AffinityMask> performanceCpus() const {
        const std::string root = "/sys/devices/system/cpu/";
        const auto present = affinityCpuList(readSmall(root + "present"));
        const auto online = affinityCpuList(readSmall(root + "online"));
        if (!present || !online || (*online & ~*present).any()) return {};
        // Prefer scheduler capacity. On kernels without it, compare immutable hardware maximum
        // frequencies using the symlink to each CPU's cpufreq policy (never scaling_max_freq).
        for (const char* attr : {"/cpu_capacity", "/cpufreq/cpuinfo_max_freq"}) {
            std::vector<std::pair<int, unsigned>> capacity;
            unsigned minimum = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
                if (!online->test(cpu)) continue;
                const auto text = readSmall(root + "cpu" + std::to_string(cpu) + attr, 64);
                const auto value = affinityTrim(text);
                unsigned score = 0;
                if (!value.empty()) {
                    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), score);
                    if (ec != std::errc{} || end != value.data() + value.size()) score = 0;
                }
                if (!score) { capacity.clear(); break; }
                if (!minimum || score < minimum) minimum = score;
                capacity.emplace_back(cpu, score);
            }
            if (capacity.empty()) continue;
            AffinityMask fast;
            for (const auto& [cpu, score] : capacity) if (score > minimum) fast.set(cpu);
            return fast.count() >= 2 ? std::optional(fast) : std::nullopt;
        }
        return {};
    }

    std::optional<AffinityMask> getAffinity(const AffinityProcess& p, const AffinityThread& t) const {
        if (threadIdentity(p, t) != Identity::Same) return {};
        const auto mask = readMask(t.tid);
        return threadIdentity(p, t) == Identity::Same ? mask : std::nullopt;
    }

    bool setAffinity(const AffinityProcess& p, const AffinityThread& t, const AffinityMask& expected,
                     const AffinityMask& next) const {
        if (!next.any() || next == expected || (next & ~expected).any()) return false;
        bool changed = false;
        changeMask(p, t, expected, next, &changed);
        return changed;
    }

    AffinityRestore restore(const AffinityProcess& p, const AffinityThread& t, const AffinityMask& installed,
                            const AffinityMask& before) const {
        return changeMask(p, t, installed, before);
    }

private:
    // No atomic compare/set or pidfd-based affinity API on target Android kernels.
    // Revalidate the mask and both identities immediately before the numerical-ID syscall.
    static AffinityRestore changeMask(const AffinityProcess& p, const AffinityThread& t,
                                      const AffinityMask& expected, const AffinityMask& next,
                                      bool* changed = nullptr) {
        if (changed) *changed = false;
        cpu_set_t native{};
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) if (next.test(cpu)) CPU_SET(cpu, &native);
        const auto first = threadIdentity(p, t);
        if (first == Identity::Gone) return AffinityRestore::Finished;
        int error = 0;
        const auto mask = readMask(t.tid, &error);
        if (error == ESRCH) return AffinityRestore::Finished;
        if (first != Identity::Same || !mask) return AffinityRestore::Retry;
        const auto last = threadIdentity(p, t);
        if (last == Identity::Gone) return AffinityRestore::Finished;
        if (last != Identity::Same) return AffinityRestore::Retry;
        if (*mask != expected) return AffinityRestore::Finished;  // Outside ownership: never overwrite.
        if (sched_setaffinity(t.tid, sizeof(native), &native) != 0)
            return errno == ESRCH ? AffinityRestore::Finished : AffinityRestore::Retry;
        if (changed) *changed = true;
        return AffinityRestore::Finished;
    }
};

}  // namespace kin
