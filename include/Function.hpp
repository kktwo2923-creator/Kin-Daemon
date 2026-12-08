#pragma once

#include <cstring>
#include <cerrno>
#include <atomic>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdlib>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <thread>
#include <atomic>
#include "JsonConfig.hpp"
#include "Config.hpp"
#include "Utils.hpp"
#include "RuntimeHints.hpp"
#include "Logger.hpp"
#include "GpuLimitGuard.hpp"

using namespace Config;

class Function {
public:
    std::atomic<bool> gpuGuardShouldExit{false};

private:
    static constexpr const char* qcomFeas = "/sys/module/perfmgr/parameters/perfmgr_enable";
    static constexpr const char* mtkFeas = "/sys/module/mtk_fpsgo/parameters/perfmgr_enable";
    static constexpr const char* ufsPath = "/sys/class/block/sda";
    static constexpr const char* cpusetPath = "/dev/cpuset/";
    static constexpr const char* cpuctlPath = "/dev/cpuctl/";
    static constexpr const char* qcomGpuPath = "/sys/class/kgsl/kgsl-3d0/";
    static constexpr const char* easSchedPath = "/proc/sys/kernel/sched_energy_aware";
    Utils utils;
    Logger logger;

    std::thread gpuGuardThread;
    std::mutex guardMtx_;
    std::condition_variable guardCv_;

    // GPU 写路径缓存：命中后跳过整条探测级联(opendir+多次access)，节点失效自动回退重探
    struct GpuPathCache { char path[128] = {0}; bool isHz = false; bool needsGov = false; bool valid = false; };
    GpuPathCache gpuMinCache_, gpuMaxCache_;
    std::mutex gpuPathMtx_;
    // Mali min/max and OPP table share the selected devfreq directory and this lock.
    char maliMinPath_[256] = {}, maliMaxPath_[256] = {}, maliOppPath_[256] = {};
    kin::MaliOpps maliOpps_;
    kin::MaliGpuLimitGuard maliGuard_;
    std::chrono::steady_clock::time_point maliNextProbe_{}, maliNextOppRead_{};
    bool maliSeen_ = false; // Stay on the Mali backend while its device is being re-probed.

    // kgsl 可用频点表硬件固定，探测一次后缓存。kgslAvailFreqs_/kgslAvailCount_ 由两个线程
    // (调度线程 gpuHwMaxMhz / GPU 守护线程 tryGpuPath)惰性初始化, 必须统一在 gpuPathMtx_ 下访问。
    int kgslAvailFreqs_[64];
    int kgslAvailCount_ = -1;
    std::atomic<int> gpuHwMaxMhz_{0};   // GPU 硬件最高频(MHz)缓存,供 auto 每状态 GPU 上限按比例计算(跨线程读)

    // 回读 min/max 频率的有效节点缓存；guard 线程与重载线程并发读写，用 atomic 消除竞争
    std::atomic<const char*> gpuMinReadPath_{nullptr};
    std::atomic<const char*> gpuMaxReadPath_{nullptr};
    // 实际写入(经频点对齐 snap 后)的 GPU min/max(MHz): 守护回读与【已应用值】比对判漂移,
    // 而非与未对齐的目标比 —— 否则目标不在频点网格上时(如 160 snap 到 220)会被永久误判为漂移。
    std::atomic<int> appliedGpuMinMhz_{0};
    std::atomic<int> appliedGpuMaxMhz_{0};

public:
    Function() = default;

    Function(const Function&) = delete;
    Function& operator=(const Function&) = delete;

    ~Function() {
        stopGuards();
    }

    // Init 时调用一次；重载 config.json 只需走 ReloadFunC
    void AllFunC() {
        cpusetFunction();
        gpuFreqControl();
        CfsSchedOpt();
        startGuards();
    }

    // 运行时重载用；重载后同步守护线程状态(enable 翻转时补启/停掉)，已运行则不重启
    void ReloadFunC() {
        cpusetFunction();
        gpuFreqControl();
        CfsSchedOpt();
        if (GpuFreq::enable) {
            startGuards(); // 幂等：已在运行则不重复启动
        } else {
            stopGuards();
        }
    }

    void startGuards() {
        gpuGuardShouldExit.store(false);

        if (GpuFreq::enable && !gpuGuardThread.joinable()) {
            gpuGuardThread = std::thread([this]() {
                gpuFreqGuard();
            });
            logger.Info("GPU频率守护线程已启动");
        }
    }

    void stopGuards() {
        {
            std::lock_guard<std::mutex> lk(guardMtx_);
            gpuGuardShouldExit.store(true);
        }
        guardCv_.notify_all();

        if (gpuGuardThread.joinable()) {
            gpuGuardThread.join();
        }
    }

    void cpusetFunction() {
        if (!Cpuset::enable) return;

        utils.FileWriteIfChangedBlocking("/dev/cpuset/top-app/cpus", Cpuset::top_app);
        utils.FileWriteIfChangedBlocking("/dev/cpuset/foreground/cpus", Cpuset::foreground);
        utils.FileWriteIfChangedBlocking("/dev/cpuset/background/cpus", Cpuset::background);
        utils.FileWriteIfChangedBlocking("/dev/cpuset/system-background/cpus", Cpuset::system_background);
        utils.FileWriteIfChangedBlocking("/dev/cpuset/restricted/cpus", Cpuset::restricted);

        logger.Debug("Cpuset OK");
    }

    bool writeSysfs(const char* path, const char* value, int valLen, bool compare = true) {
        if (!path || !value || valLen <= 0) return false;
        // GPU 节点有些只可写、不可读：只有明确读到相同值才跳过，读取失败仍照常写。
        if (compare && kin::compareNodeValue(path, std::string_view(value, static_cast<size_t>(valLen))) ==
            kin::NodeComparison::Equal) return true;

        // 新 SoC（如 SM8850）GPU sysfs 默认 0444，open 失败时 chmod 后重试
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) {
            chmod(path, 0666);
            fd = open(path, O_WRONLY | O_CLOEXEC);
            if (fd < 0) {
                const int error = errno;
                logger.Debug("GPU sysfs 打开失败（已尝试 chmod）: %s errno=%d", path, error);
                errno = error;
                return false;
            }
        }

        char buf[64];

        if (valLen + 1 >= static_cast<int>(sizeof(buf))) {
            valLen = sizeof(buf) - 2;
        }

        memcpy(buf, value, valLen);
        buf[valLen] = '\n';

        int totalLen = valLen + 1;

        ssize_t n = write(fd, buf, totalLen);
        const int error = n < 0 ? errno : EIO;
        close(fd);

        if (n != totalLen) {
            logger.Debug("GPU sysfs 写入字节数不匹配: %s wrote=%zd expect=%d errno=%d",
                         path, n, totalLen, error);
            errno = error;
            return false;
        }
        return true;
    }

    // 恢复 msm-adreno-tz 以保留 [min,max] 区间 DVFS；旧实现强制 performance 会使 min 失效
    void ensureKgslDvfsGovernor() {
        const char* govPath = "/sys/class/kgsl/kgsl-3d0/devfreq/governor";

        if (access(govPath, F_OK) != 0) return;

        char curGov[64] = {0};

        int fd = open(govPath, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return;
        ssize_t n = read(fd, curGov, sizeof(curGov) - 1);
        close(fd);
        if (n <= 0) return;

        for (int i = 0; curGov[i]; i++) {
            if (curGov[i] == '\n' || curGov[i] == '\r') {
                curGov[i] = '\0';
                break;
            }
        }

        // 仅当 governor 被钉死在 performance 时介入，否则尊重系统现状
        if (!strstr(curGov, "performance")) return;

        chmod(govPath, 0666);

        int fdw = open(govPath, O_WRONLY | O_CLOEXEC);
        if (fdw >= 0) {
            const char gov[] = "msm-adreno-tz\n";
            write(fdw, gov, sizeof(gov) - 1);
            close(fdw);
            logger.Debug("GPU governor 由 performance 恢复为 msm-adreno-tz(启用区间 DVFS)");
        }
    }

    int readKgslAvailableFreqs(int freqsOut[]) {
        // SM8850+ 新内核可能不存在 gpu_available_frequencies，用 devfreq 兜底
        static const char* paths[] = {
            "/sys/class/kgsl/kgsl-3d0/gpu_available_frequencies",
            "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/available_frequencies",
            "/sys/class/devfreq/5000000.qcom,kgsl-3d0/available_frequencies",
            "/sys/class/kgsl/kgsl-3d0/devfreq/available_frequencies",
        };

        int fd = -1;
        for (auto path : paths) {
            fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) break;
        }
        if (fd < 0) return 0;

        char buf[1024];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);

        if (n <= 0) return 0;

        buf[n] = '\0';

        int count = 0;

        for (char* p = buf; *p && count < 64;) {
            while (*p == ' ' || *p == '\n' || *p == '\t') p++;

            if (*p == '\0') break;

            freqsOut[count++] = atoi(p);

            while (*p && *p != ' ' && *p != '\n' && *p != '\t') p++;
        }

        return count;
    }

    int snapGpuFreq(int targetHz, const int availFreqs[], int count, bool isMax) {
        if (count <= 0) return targetHz;

        int best = -1;
        int bestDiff = 0x7FFFFFFF;

        for (int i = 0; i < count; i++) {
            int f = availFreqs[i];
            if (f <= 0) continue;

            if (isMax) {
                if (f <= targetHz) {
                    int diff = targetHz - f;
                    if (diff < bestDiff) {
                        bestDiff = diff;
                        best = f;
                    }
                }
            } else {
                if (f >= targetHz) {
                    int diff = f - targetHz;
                    if (diff < bestDiff) {
                        bestDiff = diff;
                        best = f;
                    }
                }
            }
        }

        if (best < 0) {
            bestDiff = 0x7FFFFFFF;

            for (int i = 0; i < count; i++) {
                if (availFreqs[i] <= 0) continue;

                int diff = availFreqs[i] > targetHz
                               ? availFreqs[i] - targetHz
                               : targetHz - availFreqs[i];

                if (diff < bestDiff) {
                    bestDiff = diff;
                    best = availFreqs[i];
                }
            }
        }

        return best > 0 ? best : targetHz;
    }

    bool tryGpuPath(const char* path, int mhzValue, bool isHz, bool needsGov, const char* label) {
        if (!path || !label) return false;
        if (mhzValue <= 0) return true;
        if (access(path, F_OK) != 0) return false;

        if (needsGov) {
            ensureKgslDvfsGovernor();
        }

        long long valueToWriteLL = isHz
                                       ? static_cast<long long>(mhzValue) * 1000000LL
                                       : static_cast<long long>(mhzValue);

        if (valueToWriteLL <= 0 || valueToWriteLL > 2147483647LL) {
            logger.Warn("GPU频率数值异常: path=%s value=%lld", path, valueToWriteLL);
            return false;
        }

        int valueToWrite = static_cast<int>(valueToWriteLL);

        bool isMax = false;
        if (label[0] == 'm' && label[1] == 'a') {
            isMax = true;
        }

        if (isHz && strstr(path, "kgsl")) {
            if (kgslAvailCount_ < 0) kgslAvailCount_ = readKgslAvailableFreqs(kgslAvailFreqs_);
            int availCount = kgslAvailCount_;

            if (availCount > 0) {
                int snapped = snapGpuFreq(valueToWrite, kgslAvailFreqs_, availCount, isMax);

                if (snapped != valueToWrite) {
                    logger.Debug("GPU频率校准: %d -> %d, path=%s", valueToWrite, snapped, path);
                    valueToWrite = snapped;
                }
            }
        }

        char valStr[32];
        int len = FastSnprintf(valStr, sizeof(valStr), "%d", valueToWrite);

        if (len <= 0) return false;

        bool ok = writeSysfs(path, valStr, len);

        if (ok) {
            logger.Debug("GPU频率写入成功: %s = %s", path, valStr);
            // 记录【实际写入(snap 对齐后)的 MHz】, 供守护回读判漂移时与之比对(而非与未对齐目标比)。
            int appliedMhz = isHz ? (int)(valueToWrite / 1000000) : valueToWrite;
            if (appliedMhz > 0) {
                if (isMax) appliedGpuMaxMhz_.store(appliedMhz, std::memory_order_relaxed);
                else       appliedGpuMinMhz_.store(appliedMhz, std::memory_order_relaxed);
            }
        } else {
            logger.Debug("GPU频率写入失败: %s = %s", path, valStr);
        }

        return ok;
    }

    static bool missingMaliNode(int error) { return error == ENOENT || error == ENOTDIR; }

    void invalidateMaliIfMissing(int error) {
        if (!missingMaliNode(error)) return;
        maliMinPath_[0] = maliMaxPath_[0] = maliOppPath_[0] = '\0';
        maliOpps_ = {};
        maliGuard_ = {};
        maliNextOppRead_ = {};
        maliNextProbe_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    }

    // Called with gpuPathMtx_. True means Mali owns this backend, including a
    // bounded recovery window with no selected nodes. Never fall through to KGSL.
    bool selectMaliLocked() {
        if (maliMaxPath_[0]) return true;
        const auto now = std::chrono::steady_clock::now();
        if (now < maliNextProbe_) return maliSeen_;
        maliNextProbe_ = now + std::chrono::seconds(30);
        const auto select = [&](const char* name) {
            int n = snprintf(maliOppPath_, sizeof(maliOppPath_), "/sys/class/devfreq/%s/available_frequencies", name);
            if (n <= 0 || static_cast<size_t>(n) >= sizeof(maliOppPath_)) {
                maliOppPath_[0] = '\0';
                return false;
            }
            snprintf(maliMaxPath_, sizeof(maliMaxPath_), "/sys/class/devfreq/%s/max_freq", name);
            snprintf(maliMinPath_, sizeof(maliMinPath_), "/sys/class/devfreq/%s/min_freq", name);
            for (const char* path : {maliMaxPath_, maliMinPath_, maliOppPath_}) {
                if (access(path, F_OK) != 0 && missingMaliNode(errno)) {
                    maliMinPath_[0] = maliMaxPath_[0] = maliOppPath_[0] = '\0';
                    return false;
                }
            }
            // EACCES/EBUSY are not evidence that this instance disappeared.
            // Keep this group and let conservative readback handling retry it.
            maliSeen_ = true;
            maliOpps_ = {};
            maliNextOppRead_ = {};
            maliGuard_ = {};
            return true;
        };
        if (DIR* dir = opendir("/sys/class/devfreq/")) {
            while (const auto* entry = readdir(dir)) {
                const std::string_view name(entry->d_name);
                if (name.size() > 5 && name.ends_with(".mali") && select(entry->d_name)) break;
            }
            closedir(dir);
        }
        if (maliMaxPath_[0] || select("13000000.mali") || select("13040000.mali")) return true;
        return maliSeen_;
    }

    size_t readMaliText(const char* path, char* buf, size_t size) {
        if (!path[0]) return 0; // Do not extend the probe backoff on an empty selection.
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) { invalidateMaliIfMissing(errno); return 0; }
        ssize_t n;
        do { n = read(fd, buf, size); } while (n < 0 && errno == EINTR);
        const int error = n < 0 ? errno : 0;
        close(fd);
        invalidateMaliIfMissing(error);
        return n > 0 && static_cast<size_t>(n) < size ? static_cast<size_t>(n) : 0;
    }

    const kin::MaliOpps& maliOppsLocked() {
        const auto now = std::chrono::steady_clock::now();
        if (!maliOpps_.count && now >= maliNextOppRead_) {
            maliNextOppRead_ = now + std::chrono::seconds(30);
            char buf[4097];
            maliOpps_.parse({buf, readMaliText(maliOppPath_, buf, sizeof(buf))});
        }
        return maliOpps_;
    }

    kin::GpuHz readMaliLocked(bool maximum) {
        const char* path = maximum ? maliMaxPath_ : maliMinPath_;
        char buf[64];
        return kin::parseGpuHz({buf, readMaliText(path, buf, sizeof(buf))});
    }

    bool applyMaliLocked(int mhzMin, int mhzMax) {
        return maliGuard_.apply(mhzMin, mhzMax, maliOppsLocked(),
            [this](bool max) { return readMaliLocked(max); },
            [this](bool max, kin::GpuHz hz) {
                const char* path = max ? maliMaxPath_ : maliMinPath_;
                if (!path[0]) return false;
                char buf[32];
                const int len = snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(hz));
                const bool wrote = writeSysfs(path, buf, len, false);
                if (!wrote) invalidateMaliIfMissing(errno);
                return wrote;
            });
    }

    // Explicit profile/config changes use the same verified release rule as FSM
    // changes, not a blind write of a higher cap over a tighter live value.
    bool applyMaliIfSelected(int mhzMin, int mhzMax) {
        std::lock_guard<std::mutex> lk(gpuPathMtx_);
        if (!selectMaliLocked()) return false;
        applyMaliLocked(mhzMin, mhzMax);
        return true;
    }

    // 写成功则记入缓存，后续直写该节点
    bool tryGpuPathCache(GpuPathCache& c, const char* path, int mhz,
                         bool isHz, bool needsGov, const char* label) {
        if (!tryGpuPath(path, mhz, isHz, needsGov, label)) return false;
        snprintf(c.path, sizeof(c.path), "%s", path);
        c.isHz = isHz;
        c.needsGov = needsGov;
        c.valid = true;
        return true;
    }

    bool tryGpuMaxPaths(int mhzMax) {
        if (mhzMax <= 0) return true;
        std::lock_guard<std::mutex> lk(gpuPathMtx_);

        if (gpuMaxCache_.valid) {
            if (tryGpuPath(gpuMaxCache_.path, mhzMax, gpuMaxCache_.isHz, gpuMaxCache_.needsGov, "max"))
                return true;
            gpuMaxCache_.valid = false; // 节点失效，重走级联探测
        }

        // SM8850+ 新内核 devfreq 挂载在 /sys/class/devfreq/<addr>.qcom,kgsl-3d0/，旧软链可能不存在
        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/max_freq",
                       mhzMax, true, true, "max"))
            return true;
        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/devfreq/5000000.qcom,kgsl-3d0/max_freq",
                       mhzMax, true, true, "max"))
            return true;
        // 骁龙855/SM8150=2c00000, 骁龙800/801=fdb00000
        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/devfreq/2c00000.qcom,kgsl-3d0/max_freq",
                       mhzMax, true, true, "max"))
            return true;
        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/devfreq/fdb00000.qcom,kgsl-3d0/max_freq",
                       mhzMax, true, true, "max"))
            return true;

        if (tryGpuPathCache(gpuMaxCache_, "/sys/kernel/gpu/gpu_max_clock", mhzMax, false, false, "max"))
            return true;

        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/kgsl/kgsl-3d0/devfreq/max_freq", mhzMax, true, true, "max"))
            return true;

        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/kgsl/kgsl-3d0/max_gpuclk", mhzMax, true, false, "max"))
            return true;

        if (tryGpuPathCache(gpuMaxCache_, "/sys/class/kgsl/kgsl-3d0/max_clock_mhz", mhzMax, false, false, "max"))
            return true;

        return false;
    }

    bool tryGpuMinPaths(int mhzMin) {
        if (mhzMin <= 0) return true;
        std::lock_guard<std::mutex> lk(gpuPathMtx_);

        if (gpuMinCache_.valid) {
            if (tryGpuPath(gpuMinCache_.path, mhzMin, gpuMinCache_.isHz, gpuMinCache_.needsGov, "min"))
                return true;
            gpuMinCache_.valid = false;
        }

        if (tryGpuPathCache(gpuMinCache_, "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/min_freq",
                       mhzMin, true, true, "min"))
            return true;
        if (tryGpuPathCache(gpuMinCache_, "/sys/class/devfreq/5000000.qcom,kgsl-3d0/min_freq",
                       mhzMin, true, true, "min"))
            return true;
        // 骁龙855/SM8150=2c00000, 骁龙800/801=fdb00000
        if (tryGpuPathCache(gpuMinCache_, "/sys/class/devfreq/2c00000.qcom,kgsl-3d0/min_freq",
                       mhzMin, true, true, "min"))
            return true;
        if (tryGpuPathCache(gpuMinCache_, "/sys/class/devfreq/fdb00000.qcom,kgsl-3d0/min_freq",
                       mhzMin, true, true, "min"))
            return true;

        if (tryGpuPathCache(gpuMinCache_, "/sys/kernel/gpu/gpu_min_clock", mhzMin, false, false, "min"))
            return true;

        if (tryGpuPathCache(gpuMinCache_, "/sys/class/kgsl/kgsl-3d0/devfreq/min_freq", mhzMin, true, true, "min"))
            return true;

        if (tryGpuPathCache(gpuMinCache_, "/sys/class/kgsl/kgsl-3d0/min_clock_mhz", mhzMin, false, false, "min"))
            return true;

        return false;
    }

    bool tryGpuPwrlevel(int mhzMax, int mhzMin, bool& maxDone, bool& minDone) {
        maxDone = (mhzMax <= 0);
        minDone = (mhzMin <= 0);

        const char* availPath  = "/sys/class/kgsl/kgsl-3d0/gpu_available_frequencies";
        const char* numPwrPath = "/sys/class/kgsl/kgsl-3d0/num_pwrlevels";
        const char* maxPwrPath = "/sys/class/kgsl/kgsl-3d0/max_pwrlevel";
        const char* minPwrPath = "/sys/class/kgsl/kgsl-3d0/min_pwrlevel";

        if (access(numPwrPath, F_OK) != 0 || access(availPath, F_OK) != 0) {
            return false;
        }

        int numPwrlevels = utils.readInt(numPwrPath);
        if (numPwrlevels <= 0) return false;

        int fd = open(availPath, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;

        char readBuf[1024];
        ssize_t n = read(fd, readBuf, sizeof(readBuf) - 1);
        close(fd);

        if (n <= 0) return false;

        readBuf[n] = '\0';

        int freqs[64];
        int freqCount = 0;

        for (char* p = readBuf; *p && freqCount < 64;) {
            while (*p == ' ' || *p == '\n' || *p == '\t') p++;

            if (*p == '\0') break;

            freqs[freqCount++] = atoi(p);

            while (*p && *p != ' ' && *p != '\n' && *p != '\t') p++;
        }

        if (freqCount <= 0) return false;

        // kgsl 的 pwrlevel 0 = 最高频; available_frequencies 多数平台按降序输出(下标即 pwrlevel),
        // 但也有内核升序输出 —— 直接用下标会把"限频"写成"满频"。按首尾大小判断方向再换算。
        const bool desc = (freqCount < 2) || (freqs[0] > freqs[freqCount - 1]);
        auto toPwr = [&](int idx) { return desc ? idx : (freqCount - 1 - idx); };

        if (mhzMax > 0) {
            long long targetHzLL = static_cast<long long>(mhzMax) * 1000000LL;
            if (targetHzLL > 2147483647LL) return maxDone && minDone;

            int targetHz = static_cast<int>(targetHzLL);
            // 默认"最低档"(pwrlevel = freqCount-1), 防目标低于全部档位时误写成最高档。
            int bestIdx = desc ? (freqCount - 1) : 0;
            int bestDiff = 0x7FFFFFFF;

            for (int i = 0; i < freqCount; i++) {
                if (freqs[i] <= targetHz) {
                    int diff = targetHz - freqs[i];

                    if (diff < bestDiff) {
                        bestDiff = diff;
                        bestIdx = i;
                    }
                }
            }

            char pwrBuf[16];
            int pwrLen = FastSnprintf(pwrBuf, sizeof(pwrBuf), "%d", toPwr(bestIdx));

            if (writeSysfs(maxPwrPath, pwrBuf, pwrLen)) {
                maxDone = true;
            }
        }

        if (mhzMin > 0) {
            long long targetHzLL = static_cast<long long>(mhzMin) * 1000000LL;
            if (targetHzLL > 2147483647LL) return maxDone && minDone;

            int targetHz = static_cast<int>(targetHzLL);
            int bestIdx2 = desc ? (freqCount - 1) : 0;
            int bestDiff = 0x7FFFFFFF;

            for (int i = 0; i < freqCount; i++) {
                if (freqs[i] >= targetHz) {
                    int diff = freqs[i] - targetHz;

                    if (diff < bestDiff) {
                        bestDiff = diff;
                        bestIdx2 = i;
                    }
                }
            }

            char pwrBuf[16];
            int pwrLen = FastSnprintf(pwrBuf, sizeof(pwrBuf), "%d", toPwr(bestIdx2));

            if (writeSysfs(minPwrPath, pwrBuf, pwrLen)) {
                minDone = true;
            }
        }

        return maxDone && minDone;
    }

    void gpuFreqControl() {
        int mhzMin = Fastatoi(GpuFreq::min_freq.c_str());
        int mhzMax = Fastatoi(GpuFreq::max_freq.c_str());

        if (mhzMin <= 0 && mhzMax <= 0) return;
        if (applyMaliIfSelected(mhzMin, mhzMax)) return;
        if (mhzMin > 0 && mhzMax > 0 && mhzMin > mhzMax) mhzMin = mhzMax;   // 防 min>max 倒挂

        bool minOk = true;
        bool maxOk = true;

        if (mhzMin > 0) {
            minOk = tryGpuMinPaths(mhzMin);
        }

        if (mhzMax > 0) {
            maxOk = tryGpuMaxPaths(mhzMax);
        }

        if ((!minOk && mhzMin > 0) || (!maxOk && mhzMax > 0)) {
            bool pwrMaxDone = false, pwrMinDone = false;
            tryGpuPwrlevel(maxOk ? 0 : mhzMax, minOk ? 0 : mhzMin, pwrMaxDone, pwrMinDone);
            if (!maxOk && pwrMaxDone) maxOk = true;
            if (!minOk && pwrMinDone) minOk = true;
        }

        if (minOk && maxOk) {
            logger.Debug("GPU频率已设置: 目标 min=%dMHz max=%dMHz (实测 min=%dMHz)",
                        mhzMin, mhzMax, readCurrentGpuMinMhz());
        } else {
            logger.Warn("GPU频率设置可能未完全生效: minOk=%d maxOk=%d",
                        minOk ? 1 : 0,
                        maxOk ? 1 : 0);
        }
    }

    void gpuFreqControlCustom(const string_t& customMin, const string_t& customMax) {
        int mhzMin = Fastatoi(customMin.c_str());
        int mhzMax = Fastatoi(customMax.c_str());

        if (mhzMin <= 0 && mhzMax <= 0) return;
        if (applyMaliIfSelected(mhzMin, mhzMax)) return;
        if (mhzMin > 0 && mhzMax > 0 && mhzMin > mhzMax) mhzMin = mhzMax;   // 防 min>max 倒挂

        bool minOk = true;
        bool maxOk = true;

        if (mhzMin > 0) {
            minOk = tryGpuMinPaths(mhzMin);
        }

        if (mhzMax > 0) {
            maxOk = tryGpuMaxPaths(mhzMax);
        }

        if ((!minOk && mhzMin > 0) || (!maxOk && mhzMax > 0)) {
            bool pwrMaxDone = false, pwrMinDone = false;
            tryGpuPwrlevel(maxOk ? 0 : mhzMax, minOk ? 0 : mhzMin, pwrMaxDone, pwrMinDone);
        }

        logger.Debug("GPU频率(画像): min=%dMHz max=%dMHz", mhzMin, mhzMax);
    }

    // GPU 硬件最高频(MHz)。读频点表/devfreq max_freq 兜底并缓存;读不到或不在合理范围返回 0
    // (调用方据此跳过"每状态 GPU 上限",回退到 config GPU,保证安全)。
    int gpuHwMaxMhz() {
        int cached = gpuHwMaxMhz_.load(std::memory_order_acquire);
        if (cached > 0) return cached;
        // kgslAvailFreqs_/kgslAvailCount_ 与 tryGpuPath 共享, 调度线程与 GPU 守护线程都可能首次填表 ——
        // 必须在 gpuPathMtx_ 下惰性初始化, 否则两线程并发写同一数组 + 读到撕裂的 count/半填表(数据竞争/UB)。
        std::lock_guard<std::mutex> lk(gpuPathMtx_);
        cached = gpuHwMaxMhz_.load(std::memory_order_relaxed);
        if (cached > 0) return cached;
        if (selectMaliLocked()) {
            // max_freq is live, NOT a hardware constant. Round the true maximum
            // up when returning integer MHz so 100% can select that exact OPP.
            const auto hz = maliOppsLocked().floor(10000000000LL);
            return static_cast<int>((hz + kin::kGpuHzPerMhz - 1) / kin::kGpuHzPerMhz);
        }
        if (kgslAvailCount_ < 0) kgslAvailCount_ = readKgslAvailableFreqs(kgslAvailFreqs_);
        int maxv = 0;
        for (int i = 0; i < kgslAvailCount_; i++)
            if (kgslAvailFreqs_[i] > maxv) maxv = kgslAvailFreqs_[i];
        int mhz = 0;
        if (maxv > 100000)  mhz = maxv / 1000000;   // Hz→MHz
        else if (maxv > 0)  mhz = maxv;             // 已是 MHz
        if (mhz <= 0) {
            static const char* mp[] = {
                "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/max_freq",
                "/sys/class/devfreq/5000000.qcom,kgsl-3d0/max_freq",
                "/sys/class/kgsl/kgsl-3d0/devfreq/max_freq",
            };
            for (auto p : mp) { int v = utils.readInt(p); if (v > 100000) { mhz = v / 1000000; break; } }
        }
        if (mhz >= 200 && mhz <= 2000) {   // 仅合理范围才采用
            gpuHwMaxMhz_.store(mhz, std::memory_order_release);
            return mhz;
        }
        return 0;
    }

    // GPU 硬件最低频(MHz)。取可用频点表的最小值, 兜底 devfreq/min_freq; 读不到或不在合理范围返回 0。
    // 供风驰游戏态把 GPU 下限顶到硬件地板(与 gpuHwMaxMhz 对称, 一并写硬件极限)。
    int gpuHwMinMhz() {
        // 与 gpuHwMaxMhz 共享频点表, 必须在 gpuPathMtx_ 下惰性初始化(防并发填表撕裂)。
        std::lock_guard<std::mutex> lk(gpuPathMtx_);
        if (selectMaliLocked())
            return static_cast<int>(maliOppsLocked().ceil(1) / kin::kGpuHzPerMhz);
        if (kgslAvailCount_ < 0) kgslAvailCount_ = readKgslAvailableFreqs(kgslAvailFreqs_);
        int minv = 0;
        for (int i = 0; i < kgslAvailCount_; i++)
            if (minv == 0 || (kgslAvailFreqs_[i] > 0 && kgslAvailFreqs_[i] < minv))
                minv = kgslAvailFreqs_[i];
        int mhz = 0;
        if (minv > 100000)  mhz = minv / 1000000;   // Hz→MHz
        else if (minv > 0)  mhz = minv;             // 已是 MHz
        if (mhz <= 0) {
            static const char* mp[] = {
                "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/min_freq",
                "/sys/class/devfreq/5000000.qcom,kgsl-3d0/min_freq",
                "/sys/class/kgsl/kgsl-3d0/devfreq/min_freq",
            };
            for (auto p : mp) { int v = utils.readInt(p); if (v > 100000) { mhz = v / 1000000; break; } }
        }
        if (mhz >= 100 && mhz <= 1000) return mhz;   // 仅合理范围才采用
        return 0;
    }

    // 回读当前 GPU 最高频(MHz), 与 readCurrentGpuMinMhz 对称; 供守护检测 max 被 ROM 顶高后立即纠正。
    int readCurrentGpuMaxMhz() {
        {
            std::lock_guard<std::mutex> lk(gpuPathMtx_);
            if (selectMaliLocked()) {
                const auto hz = readMaliLocked(true);
                return hz ? static_cast<int>(hz / kin::kGpuHzPerMhz) : -1;
            }
        }
        return readLegacyGpuMaxMhz();
    }

    int readLegacyGpuMaxMhz() {
        static constexpr const char* mhzPath = "/sys/class/kgsl/kgsl-3d0/max_clock_mhz"; // 高通 kgsl, MHz
        const char* cached = gpuMaxReadPath_.load(std::memory_order_relaxed);
        if (cached) {
            int v = utils.readInt(cached);
            if (v > 0) return cached == mhzPath ? v : v / 1000000;
            gpuMaxReadPath_.store(nullptr, std::memory_order_relaxed);
        }
        int v = utils.readInt(mhzPath);
        if (v > 0) { gpuMaxReadPath_.store(mhzPath, std::memory_order_relaxed); return v; }
        static constexpr const char* hzPaths[] = {
            "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/max_freq",
            "/sys/class/devfreq/5000000.qcom,kgsl-3d0/max_freq",
            "/sys/class/kgsl/kgsl-3d0/devfreq/max_freq",
        };
        for (auto p : hzPaths) {
            v = utils.readInt(p);
            if (v > 0) { gpuMaxReadPath_.store(p, std::memory_order_relaxed); return v / 1000000; } // Hz -> MHz
        }
        return -1;
    }

    // 回读当前 GPU 最低频(MHz)。OnePlus 等 ROM 的 GPU 管理会周期性覆盖 min,
    // 守护据此判断是否被改动并立即纠正。读不到返回 -1。
    int readCurrentGpuMinMhz() {
        {
            std::lock_guard<std::mutex> lk(gpuPathMtx_);
            if (selectMaliLocked()) {
                const auto hz = readMaliLocked(false);
                return hz ? static_cast<int>(hz / kin::kGpuHzPerMhz) : -1;
            }
        }
        return readLegacyGpuMinMhz();
    }

    int readLegacyGpuMinMhz() {
        static constexpr const char* mhzPath = "/sys/class/kgsl/kgsl-3d0/min_clock_mhz"; // 高通 kgsl, MHz
        // 缓存有效节点：稳态每次回读只 open 一个节点，不重复探测 4 条路径。
        // 单 atomic 指针即可，是否 MHz 由指针身份(== mhzPath)推导，避免双字段撕裂。
        const char* cached = gpuMinReadPath_.load(std::memory_order_relaxed);
        if (cached) {
            int v = utils.readInt(cached);
            if (v > 0) return cached == mhzPath ? v : v / 1000000;
            gpuMinReadPath_.store(nullptr, std::memory_order_relaxed);
        }
        int v = utils.readInt(mhzPath);
        if (v > 0) { gpuMinReadPath_.store(mhzPath, std::memory_order_relaxed); return v; }
        static constexpr const char* hzPaths[] = {
            "/sys/class/devfreq/3d00000.qcom,kgsl-3d0/min_freq",
            "/sys/class/devfreq/5000000.qcom,kgsl-3d0/min_freq",
            "/sys/class/kgsl/kgsl-3d0/devfreq/min_freq",
        };
        for (auto p : hzPaths) {
            v = utils.readInt(p);
            if (v > 0) { gpuMinReadPath_.store(p, std::memory_order_relaxed); return v / 1000000; } // Hz -> MHz
        }
        return -1;
    }

    void applyGpuFreqOnce(int mhzMin, int mhzMax) {
        // 防 min>max 倒挂: auto/FSM 每状态压低 max 时, 若 config 配了较高 GPU min 会出现 min>max,
        // 部分 kgsl/devfreq 驱动会拒绝(EINVAL)或把 GPU 钳在高 min 卡死省电意图。min 不超过 max。
        if (mhzMin > 0 && mhzMax > 0 && mhzMin > mhzMax) mhzMin = mhzMax;
        bool minOk = true, maxOk = true;
        if (mhzMin > 0) {
            minOk = tryGpuMinPaths(mhzMin);
        }
        if (mhzMax > 0) {
            maxOk = tryGpuMaxPaths(mhzMax);
        }
        if ((!minOk && mhzMin > 0) || (!maxOk && mhzMax > 0)) {
            bool pwrMaxDone = false, pwrMinDone = false;
            tryGpuPwrlevel(maxOk ? 0 : mhzMax, minOk ? 0 : mhzMin, pwrMaxDone, pwrMinDone);
            if (!maxOk && pwrMaxDone) maxOk = true;
            if (!minOk && pwrMinDone) minOk = true;
            if ((!minOk && mhzMin > 0) || (!maxOk && mhzMax > 0)) {
                logger.Warn("GPU频率写入未完全生效 (min=%d max=%d, minOk=%d maxOk=%d) — 检查 root/SELinux/驱动支持",
                            mhzMin, mhzMax, minOk ? 1 : 0, maxOk ? 1 : 0);
            }
        }
    }

    void gpuFreqGuard() {
        if (!GpuFreq::enabled.load()) return;

        // 自适应轮询：1s 快轮询防御 ROM(风驰/perfd)覆盖；连续 kStableN 次回读无漂移则
        // 退避一级(+1s, 上限 3s)；Mali 不强写，旧 KGSL 路径仍保留 ~10s 兜底。
        constexpr int kFastMs  = 1000;   // 亮屏
        constexpr int kMaxMs   = 3000;
        constexpr int kIdleFastMs = 10000;  // 息屏: GPU 无负载、FSM 目标 120s 才变, 1s 回读纯空转
        constexpr int kIdleMaxMs  = 30000;
        constexpr int kStableN = 5;
        constexpr int kForceMs = 10000;

        logger.Info("GPU守护已启动: 1秒回读纠正, 稳定后退避至 %d 秒", kMaxMs / 1000);

        int lastTargetMin = -1;
        int lastTargetMax = -1;
        int intervalMs    = kFastMs;
        int stableCount   = 0;
        int sinceForceMs  = 0;

        std::unique_lock<std::mutex> lk(guardMtx_);
        while (!gpuGuardShouldExit.load()) {
            lk.unlock();
            // 读原子快照而非全局 string：重载线程并发改写 string 时读 c_str() 是悬垂指针 UB
            int mhzMin = GpuFreq::min_mhz.load(std::memory_order_relaxed);
            int mhzMax = GpuFreq::max_mhz.load(std::memory_order_relaxed);
            // 息屏分档: 把快轮询/退避上限一起抬高。亮屏后第一轮就会把 intervalMs 拉回 1s
            // (下面的漂移检测/目标变化仍走 kFastMs, 不会漏纠)。
            const bool screenOff = kin::gScreenOff.load(std::memory_order_relaxed) != 0;
            const int fastMs = screenOff ? kIdleFastMs : kFastMs;
            const int maxMs  = screenOff ? kIdleMaxMs  : kMaxMs;
            if (intervalMs < fastMs) intervalMs = fastMs;
            if (intervalMs > maxMs)  intervalMs = maxMs;

            bool mali = false;
            bool maliCorrected = false;
            {
                std::lock_guard<std::mutex> gpuLock(gpuPathMtx_);
                if (selectMaliLocked()) {
                    mali = true;
                    mhzMin = GpuFreq::min_mhz.load(std::memory_order_relaxed);
                    mhzMax = GpuFreq::max_mhz.load(std::memory_order_relaxed);
                    if (GpuFreq::enabled.load(std::memory_order_relaxed) && (mhzMin > 0 || mhzMax > 0))
                        maliCorrected = applyMaliLocked(mhzMin, mhzMax);
                }
            }
            if (mali) {
                // Only actual corrections/target changes reset the backoff. There
                // is deliberately no elapsed-time rewrite for a Mali cap.
                if (maliCorrected || mhzMin != lastTargetMin || mhzMax != lastTargetMax) {
                    intervalMs = fastMs;
                    stableCount = 0;
                } else if (intervalMs < maxMs && ++stableCount >= kStableN) {
                    intervalMs = (intervalMs + fastMs > maxMs) ? maxMs : intervalMs + fastMs;
                    stableCount = 0;
                }
                lastTargetMin = mhzMin;
                lastTargetMax = mhzMax;
            } else if (mhzMin <= 0 && mhzMax <= 0) {
                intervalMs   = kFastMs;
                stableCount  = 0;
                sinceForceMs = 0;
            } else {
                bool targetChanged = (mhzMin != lastTargetMin) || (mhzMax != lastTargetMax);
                // 回读真实 min/max: 被 ROM(风驰/perfd)改回则立刻纠正。
                // 与【实际写入(snap 对齐后)的值】比对而非与目标比 —— 目标若不在频点网格(如 160 被 snap 到 220),
                // 与目标比会永远不等被误判为漂移, 守护永不退避、每秒空写。applied<=0 时回退用目标(尚未应用过)。
                bool drifted = false;
                if (mhzMin > 0) {
                    int cur = readLegacyGpuMinMhz();
                    int applied = appliedGpuMinMhz_.load(std::memory_order_relaxed);
                    int ref = (applied > 0) ? applied : mhzMin;
                    if (cur > 0 && cur != ref) drifted = true;
                }
                // 原实现只查 min 漂移, 不查 max → ROM 顶高 GPU max 后只能等 ~10s 兜底才纠回,
                // FSM 每状态 GPU 上限(空闲压低)被架空。补上 max 漂移检测, 1s 内纠正。
                if (!drifted && mhzMax > 0) {
                    int curMax = readLegacyGpuMaxMhz();
                    int applied = appliedGpuMaxMhz_.load(std::memory_order_relaxed);
                    int ref = (applied > 0) ? applied : mhzMax;
                    if (curMax > 0 && curMax != ref) drifted = true;
                }
                sinceForceMs += intervalMs;
                bool force = (sinceForceMs >= kForceMs);  // ~10s 兜底强制一次

                if (targetChanged || drifted || force) {
                    applyGpuFreqOnce(mhzMin, mhzMax);
                    lastTargetMin = mhzMin;
                    lastTargetMax = mhzMax;
                    if (force) sinceForceMs = 0;
                }

                if (targetChanged || drifted) {
                    if (drifted && intervalMs != kFastMs)
                        logger.Debug("GPU min/max 漂移(被系统覆盖), 恢复 1s 快轮询");
                    intervalMs  = kFastMs;
                    stableCount = 0;
                } else if (intervalMs < maxMs && ++stableCount >= kStableN) {
                    intervalMs  = (intervalMs + fastMs > maxMs) ? maxMs : intervalMs + fastMs;
                    stableCount = 0;
                }
            }

            lk.lock();
            // 单次定时等待替代 10×100ms 碎片睡眠，唤醒数 10/s → ≤1/s；退出时被 notify 即刻返回
            guardCv_.wait_for(lk, std::chrono::milliseconds(intervalMs),
                              [this] { return gpuGuardShouldExit.load(); });
        }

        logger.Info("GPU守护已停止");
    }

    void CfsSchedOpt() {
        if (!Scheduler::enable) return;

        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_schedstats", Scheduler::Sched_schedstats ? "1" : "0");
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_latency_ns", Scheduler::Sched_latency_ns);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_migration_cost_ns", Scheduler::Sched_migration_cost_ns);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_min_granularity_ns", Scheduler::Sched_min_granularity_ns);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_wakeup_granularity_ns", Scheduler::Sched_wakeup_granularity_ns);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_nr_migrate", Scheduler::Sched_nr_migrate);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_util_clamp_min", Scheduler::Sched_util_clamp_min);
        utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_util_clamp_max", Scheduler::Sched_util_clamp_max);

        if (checkEasSched()) {
            utils.FileWriteIfChangedBlocking("/proc/sys/kernel/sched_energy_aware", Scheduler::Sched_energy_aware ? "1" : "0");
            logger.Info(Scheduler::Sched_energy_aware ? "已开启EAS调度器" : "已关闭EAS调度器");
        } else {
            logger.Warn("您的设备并不支持EAS调度器");
        }

        logger.Debug("Sched_energy_aware调整为: %s", Scheduler::Sched_energy_aware ? "开启" : "关闭");
        logger.Debug("Sched_schedstats调整为: %s", Scheduler::Sched_schedstats ? "开启" : "关闭");
        logger.Debug("Sched_latency_ns调整为: %s", Scheduler::Sched_latency_ns.c_str());
        logger.Debug("Sched_migration_cost_ns调整为: %s", Scheduler::Sched_migration_cost_ns.c_str());
        logger.Debug("Sched_wakeup_granularity_ns调整为: %s", Scheduler::Sched_wakeup_granularity_ns.c_str());
        logger.Debug("Sched_nr_migrate调整为: %s", Scheduler::Sched_nr_migrate.c_str());
        logger.Debug("Sched_util_clamp_min调整为: %s", Scheduler::Sched_util_clamp_min.c_str());
        logger.Debug("Sched_util_clamp_max调整为: %s", Scheduler::Sched_util_clamp_max.c_str());

        logger.Info("CFS调度器已优化完毕");
    }

    bool FeasFunc(bool Enable) {
        if (checkQcomFeas()) {
            utils.FileWriteIfChangedBlocking(qcomFeas, Enable ? "1" : "0");
            logger.Debug("QCOM Feas 已%s", Enable ? "开启" : "关闭");
            return true;
        }

        if (checkMtkFeas()) {
            utils.FileWriteIfChangedBlocking(mtkFeas, Enable ? "1" : "0");
            logger.Debug("MTK Feas 已%s", Enable ? "开启" : "关闭");
            return true;
        }

        return false;
    }

    bool checkQcom() const {
        return !access(qcomGpuPath, F_OK);
    }

private:
    bool checkQcomFeas() const {
        return !access(qcomFeas, F_OK);
    }

    bool checkMtkFeas() const {
        return !access(mtkFeas, F_OK);
    }

    bool checkCpuset() const {
        return !access(cpusetPath, F_OK);
    }

    bool checkEasSched() const {
        return !access(easSchedPath, F_OK);
    }

    bool isSchedulerAvailable(const char* schedulerPath, const char* schedulerName) const {
        char buf[256];

        int fd = open(schedulerPath, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;

        ssize_t len = read(fd, buf, sizeof(buf) - 1);
        close(fd);

        if (len <= 0) return false;

        buf[len] = '\0';

        return strstr(buf, schedulerName) != nullptr;
    }

    // 注: 原 findBlockDevices(char [][32]) 已删除 —— 全代码库无任何调用方(私有方法),
    // 且 strncpy 31 字节硬限制对长块设备名(如 nvme0n1p1)会截断。如需枚举块设备请重写为
    // std::vector<std::string> 接口, 避免固定长度二维数组的截断风险。

};