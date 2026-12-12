#pragma once

#include <iostream>
#include <fstream>
#include <cstring>
#include <climits>
#include <cstdlib>
#include <thread>
#include <string>
#include <vector>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/wait.h>
#include <dirent.h>
#include <sys/stat.h>
#include <cstdint>
#include <stdarg.h>
#include <stddef.h>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <unordered_map>
#include <functional>
#include <mutex>
#include <atomic>
#include <memory>
#include "LibUtils.hpp"
#include "Json/string.hpp"
#include "WindowFocus.hpp"
#include "NodeValue.hpp"
#include "NodeWriter.hpp"
#include "ForegroundCache.hpp"
#include "ForegroundObservation.hpp"
#include "PresenceCache.hpp"
#include "WriteStatus.hpp"

// Debug 构建用 -DDEBUG_DURATION=1 打开计时日志; 这里只在未定义时给默认值,
// 否则会盖掉编译期开关并触发 "DEBUG_DURATION redefined"(诊断日志永远出不来)。
#ifndef DEBUG_DURATION
#define DEBUG_DURATION 0
#endif
#define MAX_PKG_LEN 128
#define MAX_THREAD_LEN 128
#define CPU_POLICY 8 

using namespace LibUtils;

using string_t = qlib::string_t;

using std::atomic;
using std::stringstream;
using std::unordered_map;
using std::lock_guard;
using std::unique_ptr;
using std::ifstream;
using std::vector;
using std::string;
using std::string_view;
using std::thread;
using std::mutex;
using std::exception;
using std::make_unique;
using std::to_string;
using std::move;

enum class LOG_LEVEL : uint32_t {
    DEBUG = 0,
    INFO = 1,
    WARN = 2,
    ERROR = 3,
    OFF = 4,      // 静默:高于任何消息级别, Log() 里 level < OFF 恒真 → 全部过滤, 不写 log.txt
};

class Utils {
public:
    void FileWrite(const char* filePath, const char* content) noexcept {
        int fd = open(filePath, O_WRONLY | O_NONBLOCK);

        if (fd < 0) {
            // 失败仅打开 O_CREAT(不 chmod 已存在节点): 非 sysfs 的普通文件可创建,
            // 内核节点(root 已可写却失败时)不通过改权限交给其它 App(通篇检测 #10)。
            fd = open(filePath, O_WRONLY | O_CREAT | O_NONBLOCK, 0666);
        }

        if (fd >= 0) {
            write(fd, content, Faststrlen(content));
            close(fd);
        }
    }

    // sysfs/proc 专用：节点必须预先存在，绝不 chmod 或 O_CREAT。
    // 用于 SysTweaks，避免把缺失能力误当成可创建文件。
    bool FileWriteExisting(const char* filePath, const char* content) noexcept {
        if (!filePath || !content || access(filePath, F_OK) != 0) return false;
        int fd = open(filePath, O_WRONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const size_t len = Faststrlen(content);
        size_t off = 0;
        while (off < len) {
            ssize_t n = write(fd, content + off, len - off);
            if (n > 0) { off += (size_t)n; continue; }
            if (n < 0 && errno == EINTR) continue;
            close(fd);
            return false;
        }
        close(fd);
        return true;
    }


    void FileWrite(const string& filePath, const string& content) noexcept {
        int fd = open(filePath.c_str(), O_WRONLY | O_NONBLOCK);

        if (fd < 0) {
            fd = open(filePath.c_str(), O_WRONLY | O_CREAT | O_NONBLOCK, 0666);
        }

        if (fd >= 0) {
            write(fd, content.data(), content.size());
            close(fd);
        }
    }


    void FileWrite(const char* filePath, const string_t& content) noexcept {
        int fd = open(filePath, O_WRONLY | O_NONBLOCK);

        if (fd < 0) {
            // 失败仅打开 O_CREAT(不 chmod 已存在节点): 非 sysfs 的普通文件可创建,
            // 内核节点(root 已可写却失败时)不通过改权限交给其它 App(通篇检测 #10)。
            fd = open(filePath, O_WRONLY | O_CREAT | O_NONBLOCK, 0666);
        }

        if (fd >= 0) {
            write(fd, content.data(), content.size());
            close(fd);
        }
    }

    void sleep_ms(const int ms) {
        usleep(1000 * ms);
    }

    // 读当前节点并仅在值变化时写入。sysfs 节点通常不带换行，读取时仅去掉行尾空白。
    // 返回 false 表示节点不存在、读取失败或写入失败；同值跳过返回 true。
    bool FileWriteIfChangedBlocking(const char* filePath, const string_t& content) noexcept {
        if (!filePath) {
            writeStatus_.record(kin::WriteStatus::Failed);
            return false;
        }
        if (content.empty()) {
            writeStatus_.recordNode(filePath, kin::WriteStatus::Failed);
            return false;
        }
        const auto comparison = kin::compareNodeValue(
            filePath, std::string_view(content.data(), content.size()));
        if (comparison == kin::NodeComparison::Equal) {
            writeStatus_.recordNode(filePath, kin::WriteStatus::Unchanged);
            return true;
        }
        // 只有"内容超长"能确定节点值不可比较且不等于目标；读到 EBUSY/EAGAIN 等瞬态错误
        // 不能推断节点值 —— 本机 cpufreq 在簇未活跃时 open 成功、read 返回 EBUSY，
        // 旧的"读不到即判失败"会让 Kin 连写都不写就报"调速器写入失败"，并被调用方每拍重试。
        // 因此 Unreadable 降级为盲写，让真正的 write() 结果决定成败（写不进去仍是 false）。
        if (comparison == kin::NodeComparison::TooLong) {
            writeStatus_.recordNode(filePath, kin::WriteStatus::Failed);
            return false;
        }
        const bool written = FileWriteBlocking(filePath, content);
        writeStatus_.recordNode(filePath, written ? kin::WriteStatus::Written : kin::WriteStatus::Failed);
        return written;
    }

    bool FileWriteIfChangedBlocking(const char* filePath, const char* content) noexcept {
        return content && FileWriteIfChangedBlocking(filePath, string_t(content));
    }

    // 调用方刚读过节点并已决定本次写入。避免再次比较或延迟重试使旧决策失效。
    bool FileWriteObservedOnce(const char* path, std::string_view value,
                               const struct stat* expectedNode = nullptr) noexcept {
        const bool ok = kin::writeExistingNode(path, value, false, expectedNode).ok();
        writeStatus_.recordNode(path, ok ? kin::WriteStatus::Written : kin::WriteStatus::Failed);
        return ok;
    }

    void beginWriteBatch() noexcept { writeStatus_.startBatch(); }
    void endWriteBatch() noexcept { writeStatus_.endBatch(); }
    kin::WriteStatus lastWriteStatus() const noexcept { return writeStatus_.get(); }
    kin::WriteStatus writeBatchStatus() const noexcept { return writeStatus_.batch(); }
    // 本批逐节点写入结果(计数 + 失败节点路径), 供状态诊断区分"整批同值跳过"与"部分节点写失败"。
    std::string writeBatchNodeSummary() const { return writeStatus_.batchNodeSummary(); }
    std::string writeBatchFailedNodes() const { return writeStatus_.batchFailedNodes(); }

    // scaling_governor 等节点不能用 O_NONBLOCK（内核返回 EAGAIN 导致静默失败），失败时解锁权限重试
    bool FileWriteBlocking(const char* filePath, const string_t& content) noexcept {
        for (int attempt = 0; attempt < 2; ++attempt) {
            int fd = open(filePath, O_WRONLY);
            // 不 chmod 0666: root 守护不需要, 普通 App 不该因此获得内核节点写权限(通篇检测 #10)。
            if (fd >= 0) {
                ssize_t n = write(fd, content.data(), content.size());
                close(fd);
                if (n == (ssize_t)content.size()) return true;
            }
            usleep(20000); // 20ms 后重试
        }
        return false;
    }

    int readInt(const char* path) noexcept {
        auto fd = open(path, O_RDONLY);
        if (fd < 0) return 0;

        char buff[16] = { 0 };
        auto len = read(fd, buff, sizeof(buff));
        close(fd);

        if (len <= 0) return 0;

        buff[15] = 0;
        return atoi(buff);
    }

    // affected_cpus 全簇 offline 时为空，首字符不是数字即无在线核
    bool FileStartsWithDigit(const char* path) noexcept {
        int fd = open(path, O_RDONLY);
        if (fd < 0) return false;
        char buff[8] = { 0 };
        ssize_t len = read(fd, buff, sizeof(buff) - 1);
        close(fd);
        if (len <= 0) return false;
        for (ssize_t i = 0; i < len; i++) {
            char c = buff[i];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
            return (c >= '0' && c <= '9');
        }
        return false;
    }

    bool WriteInt(const char* path, int value) noexcept {
        auto fd = open(path, O_WRONLY);
        // 旧实现: 打不开就 chmod 0666 再试。守护本身 root, 这对它没有帮助,
        // 却会把内核节点交给任意非特权 App 写(通篇检测 #10)。失败只记录, 不改权限。
        if (fd < 0) {
            static std::atomic<long> lastWarnMs{0};
            const long now = (long)time(nullptr);
            if (now - lastWarnMs.load() >= 60) {
                lastWarnMs.store(now);
                fprintf(stderr, "Kin: open(O_WRONLY) failed %s errno=%d\n", path, errno);
            }
            return false;
        }
        char tmp[16];
        auto len = FastSnprintf(tmp, sizeof(tmp), "%d", value);
        const ssize_t n = write(fd, tmp, len);
        if (n != len) {
            static std::atomic<long> lastWarnMs2{0};
            const long now = (long)time(nullptr);
            if (now - lastWarnMs2.load() >= 60) {
                lastWarnMs2.store(now);
                fprintf(stderr, "Kin: write(%s) short write %zd/%d errno=%d\n", path, n, (int)len, errno);
            }
        }
        close(fd);
        return n == len;
    }

    void popenShell(const char* cmd, char* buf, size_t buf_size) {
        if (!buf || buf_size == 0) return;
        buf[0] = '\0';
        auto fp = popen(cmd, "r");
        if (!fp) return;
        if (fgets(buf, buf_size, fp) == nullptr) buf[0] = '\0';
        pclose(fp);
    }

    string getTopAppFast() {
        using Clock = std::chrono::steady_clock;
        using Ms = std::chrono::milliseconds;
        std::lock_guard<std::mutex> lk(topAppFastMtx_);
        if (topAppFastCached_ && Clock::now() - topAppFastAt_ < Ms(150)) return topAppFastValue_;
        topAppFastValue_ = scanTopApp();
        topAppFastAt_ = Clock::now();
        topAppFastCached_ = true;
        return topAppFastValue_;
    }

private:
    static string scanTopApp() {
        constexpr const char* paths[] = {"/dev/cpuset/top-app/cgroup.procs", "/dev/cpuset/top-app/tasks"};
        for (const char* path : paths) {
            const int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            // 若列表截断，不能把碰巧出现在前半段的单个包认定为唯一候选。
            char pids[8192];
            size_t used = 0;
            while (used < sizeof(pids) - 1) {
                const auto n = read(fd, pids + used, sizeof(pids) - 1 - used);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) { if (n < 0) used = 0; break; }
                used += static_cast<size_t>(n);
            }
            close(fd);
            if (used == 0) continue;
            if (used == sizeof(pids) - 1) return {};
            pids[used] = '\0';
            kin::TopAppCandidates candidates;
            char* save = nullptr;
            for (char* entry = strtok_r(pids, "\n", &save); entry; entry = strtok_r(nullptr, "\n", &save)) {
                char* end = nullptr;
                const long pid = std::strtol(entry, &end, 10);
                if (end == entry || *end || pid <= 0 || pid > INT_MAX) continue;
                char proc[64];
                snprintf(proc, sizeof(proc), "/proc/%ld/cmdline", pid);
                const int cfd = open(proc, O_RDONLY | O_CLOEXEC);
                if (cfd < 0) continue;
                char name[256];
                const auto n = read(cfd, name, sizeof(name));
                close(cfd);
                if (n <= 0) continue;
                const std::string_view cmd(name, static_cast<size_t>(n));
                const auto nul = cmd.find('\0');
                if (nul == cmd.npos && n == static_cast<ssize_t>(sizeof(name))) continue;
                candidates.add(cmd.substr(0, nul));
                if (candidates.ambiguous()) return {};
            }
            // tasks 仅用于 procs 节点不可用/空，不可把同组的辅助线程当成第二票。
            return candidates.package();
        }
        return {};
    }

public:
    // 判断包名是否仍在 top-app cpuset：小窗盖住游戏时游戏进程通常仍留在 top-app
    bool isPackageInTopApp(const char* pkg) {
        if (!pkg || !*pkg) return false;
        static const char* taskPaths[] = {
            "/dev/cpuset/top-app/tasks",
            "/dev/cpuset/top-app/cgroup.procs",
        };
        for (const char* tp : taskPaths) {
            int fd = open(tp, O_RDONLY);
            if (fd < 0) continue;
            char buf[4096];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n <= 0) continue;
            buf[n] = '\0';
            char* save = nullptr;
            for (char* tok = strtok_r(buf, "\n", &save); tok; tok = strtok_r(nullptr, "\n", &save)) {
                int pid = atoi(tok);
                if (pid <= 0) continue;
                char cmdPath[64];
                snprintf(cmdPath, sizeof(cmdPath), "/proc/%d/cmdline", pid);
                int cfd = open(cmdPath, O_RDONLY);
                if (cfd < 0) continue;
                char cmd[256] = { 0 };
                ssize_t cn = read(cfd, cmd, sizeof(cmd) - 1);
                close(cfd);
                if (cn <= 0) continue;
                cmd[cn] = '\0';
                char* colon = strchr(cmd, ':');
                if (colon) *colon = '\0';
                if (strcmp(cmd, pkg) == 0) return true;
            }
        }
        return false;
    }

    // 包进程是否还存活：扫 /proc/<pid>/cmdline，主进程或 pkg:子进程任一在即算运行。
    // 用于"游戏档保活到退出"——前台离开但进程未死时维持画像。
    bool isPackageRunning(const char* pkg) {
        if (!pkg || !*pkg) return false;
        const std::string key(pkg);
        return packagePresenceCache_.alive(key, 2000, [](const std::string& name) {
            DIR* d = opendir("/proc");
            if (!d) return false;
            bool found = false;
            struct dirent* e;
            while ((e = readdir(d)) != nullptr) {
                if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
                bool numeric = true;
                for (const char* p = e->d_name; *p; ++p)
                    if (*p < '0' || *p > '9') { numeric = false; break; }
                if (!numeric) continue;
                char cmdPath[80];   // "/proc/" + 最长数字 pid + "/cmdline", 80 足够且消除截断告警
                snprintf(cmdPath, sizeof(cmdPath), "/proc/%s/cmdline", e->d_name);
                int cfd = open(cmdPath, O_RDONLY);
                if (cfd < 0) continue;
                char cmd[256] = { 0 };
                ssize_t cn = read(cfd, cmd, sizeof(cmd) - 1);
                close(cfd);
                if (cn <= 0) continue;
                cmd[cn] = '\0';
                char* colon = strchr(cmd, ':');
                if (colon) *colon = '\0';
                if (name == cmd) { found = true; break; }
            }
            closedir(d);
            return found;
        });

    }

    // topPkg = Z 序最顶的可见标准 Task（过滤输入法/通知栏等非 standard Task）
    // visible = 所有 visible=true 的 Task 包名（供 isPackageVisible 判小窗场景）
    using ForegroundSnapshot = kin::ForegroundSnapshot;

private:
    kin::WriteStatusTracker writeStatus_;

    kin::ForegroundCache<> foregroundCache_;
    mutable std::mutex topAppFastMtx_;
    kin::PresenceCache<> packagePresenceCache_;
    std::string topAppFastValue_;
    std::chrono::steady_clock::time_point topAppFastAt_{};
    bool topAppFastCached_ = false;

public:

    // P0(v1.1b) 之后守护内禁止执行 dumpsys: 游戏全屏时 binder 进 D 态, timeout 也回收不了,
    // pclose 会永久堵住调用线程。因此这里不再构造 activity 探测命令, 直接返回无效快照 ——
    // 前台一律走"无障碍推送 + top-app cpuset"(见 getForegroundPkg / getTopAppFast)。
    // 保留函数与类型只为兼容既有调用点与将来换成 binder 直读的实现。
    ForegroundSnapshot parseForegroundOnce() {
        return ForegroundSnapshot();
    }

    ForegroundSnapshot getForegroundCached(int ttlMs) {
        // 即使 fresh/ttl=0 或查询失败，也至少间隔 2s；并发只允许一次 Activity 探测。
        // 新鲜无障碍推送在 Schedule 中直接返回，不受本缓存限制。
        return foregroundCache_.get(ttlMs, [this] { return parseForegroundOnce(); });
    }

    // ColorOS 小窗报 mode=fullscreen 而非 freeform，故用 visible=true 判游戏是否仍在渲染
    bool isPackageVisible(const char* pkg) {
        if (!pkg || !*pkg) return false;
        ForegroundSnapshot s = getForegroundCached(1200);
        if (!s.valid) return false;
        for (const auto& v : s.visible)
            if (v == pkg) return true;
        return false;
    }


    // mCurrentFocus 作为 getTopApp 回退：支持多用户（u0/u10...），"null" 表示熄屏/锁屏
    // 同上: dumpsys window 已禁用。手动档的前台靠 cpuset(getTopAppFast)。
    string getTopAppFocus() {
        return "";
    }

    string getTopApp() {
        // 三级回退：① activities 最顶可见标准 Task → ② mCurrentFocus → ③ top-app cpuset
        ForegroundSnapshot s = getForegroundCached(0);
        if (s.valid && !s.topPkg.empty()) return s.topPkg;

        string focus = getTopAppFocus();
        if (focus == "null") return "null";
        if (!focus.empty()) return focus;

        string fast = getTopAppFast();
        if (!fast.empty()) return fast;
        return "";
    }

    // dumpsys 每次约 100~300ms，TTL 缓存减少调用频率
    string getTopAppCached(int minIntervalMs = 1500) {
        using clock = std::chrono::steady_clock;
        static std::mutex   m;
        static std::atomic_flag probing = ATOMIC_FLAG_INIT;
        static std::string  lastResult = "null";
        static clock::time_point lastTime{};
        const auto now = clock::now();
        {
            std::lock_guard<std::mutex> lk(m);
            const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTime).count();
            if (since < minIntervalMs && !lastResult.empty()) return lastResult;
            // Do not queue behind a slow dumpsys or start a duplicate probe from a
            // concurrent scheduler/event thread. The previous result is safer than
            // multiplying shell processes; an empty result remains an explicit miss.
            if (probing.test_and_set(std::memory_order_acquire)) return lastResult;
        }
        // RAII: getTopApp() 若抛异常(分配失败等), 旧实现的 probing 永远不会 clear,
        // 之后这个函数会永久返回缓存的 lastResult(档位再也不跟前台变化)。
        struct ProbeGuard {
            std::atomic_flag& f;
            ~ProbeGuard() { f.clear(std::memory_order_release); }
        } guard{probing};
        const std::string r = getTopApp();
        {
            std::lock_guard<std::mutex> lk(m);
            lastResult = r;
            lastTime   = clock::now();
        }
        return r;
    }

    // v1.1b: dumpsys 在游戏前台 binder D 态会卡死调用方。
    // 多线程进程里 fork+waitpid 也会与 atfork/锁死锁。守护内【拒绝执行 dumpsys】，
    // 前台/类别改走 cpuset + 推送 + GameList/画像；非 dumpsys 命令仍可用短 popen。
    size_t popenRead(const char* cmd, char* buf, size_t len) {
        if (!buf || len == 0) return 0;
        buf[0] = '\0';
        if (!cmd || !cmd[0]) return 0;
        if (strstr(cmd, "dumpsys")) return 0;   // hard refuse
        auto fp = popen(cmd, "r");
        if (!fp) return 0;
        auto readLen = fread(buf, 1, len - 1, fp);
        pclose(fp);
        buf[readLen] = '\0';
        return readLen;
    }
};
