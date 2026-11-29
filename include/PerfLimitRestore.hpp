// 厂商性能限制组件恢复(Scene "检测到系统中可能限制性能的组件" 的对应实现)
//
// 背景: Scene(com.omarea.vtools) 的性能页会提示
//   「检测到系统中可能限制性能的组件，是否将其禁用(重启手机后还原)？」
// 它命中后做的事(jadx + assets/kr-script 确认):
//   1) qualcomm/msm_perfd_set.sh : 用 magisk 模块把 /system/vendor/bin/perfd 换成空文件
//      (mixture_hook_file → magisk_replace_file), 再 `stop perfd`。重启后由 magisk 模块撤销, 即"重启还原"。
//   2) other/thermal/set.sh : 装 scene_thermal_remover 模块, 把 find /system -name "*thermal*" 的
//      命中文件(如 thermal-engine / thermal-engine-v2)逐个替换为空文件, 并在 service.sh 里
//      `rm /data/thermal/config/*`、`rm /data/vendor/thermal/*` 清掉温控动态配置。
//   3) oppo/extreme_gt/setup.sh : 对 OPPO/一加 额外改写 sys_thermal_control_config*.xml
//      (feature_enable_item=false / *_level_item=-1)、sys_thermal_config.xml(isOpen=0)、
//      game_thermal_config.xml、QEGA_Config.txt, 并 setprop persist.sys.environment.temp 25。
//   4) oppo/extreme_gt/service.sh : 对各 thermal zone 写 emul_temp(伪造 29.5~33℃)、写 /proc/shell-temp。
//
// 本文件做的是「反向」操作: 把上述被解除限制的东西恢复成出厂限制状态。
// 这就是 Scene 那句"是否将其禁用"的逆动作 —— 保留温控/性能策略, 让厂商限制重新生效。
//
// 仅做"可安全恢复"的项目: 被替空的二进制(从 .bak 或 magisk 模块还原)、被清空的温控配置目录、
// 被改写的 prop/XML 只在可回写时恢复; 一切失败都只记日志, 绝不阻断守护启动(与 Kin 其余子系统一致)。
#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>

namespace kin {
namespace perfguard {

// ── 判定: 某个文件是否被"替空"(Scene 的手法是 0 字节空文件) ──
inline bool isEmptyFile(const char* path) {
    struct stat st{};
    if (!path || ::stat(path, &st) != 0) return false;
    return S_ISREG(st.st_mode) && st.st_size == 0;
}

inline bool exists(const char* path) {
    struct stat st{};
    return path && ::stat(path, &st) == 0;
}

// 同一 inode 只处理一次: /system/vendor/bin/x 与 /vendor/bin/x 常是同一文件(符号链接/同一分区),
// 不去重会把"被替空 1 个"误报成 2 个。
struct SeenInode {
    dev_t dev[16]{};
    ino_t ino[16]{};
    int n = 0;
    bool add(const char* path) {
        struct stat st{};
        if (::stat(path, &st) != 0) return true;   // 拿不到就当作没看过
        for (int i = 0; i < n; ++i)
            if (dev[i] == st.st_dev && ino[i] == st.st_ino) return false;
        if (n < 16) { dev[n] = st.st_dev; ino[n] = st.st_ino; ++n; }
        return true;
    }
};


// ── 场景 1: 被替空的 perfd / thermal-engine 二进制 ──
// Scene 用 magisk 模块把目标覆盖成空文件, 原件通常备份在同目录 *.bak。
// 恢复顺序: ① 同目录 .bak → ② magisk 模块里的原始文件 → ③ 放弃(只报日志)。
struct ReplacedBinary {
    const char* path;      // 被替空的目标
    const char* bakPath;   // 备份候选(.bak)
};

inline const ReplacedBinary* replacedBinaries() {
    static const ReplacedBinary kList[] = {
        { "/system/vendor/bin/perfd",                  "/system/vendor/bin/perfd.bak" },
        { "/vendor/bin/perfd",                         "/vendor/bin/perfd.bak" },
        { "/system/vendor/bin/thermal-engine",         "/system/vendor/bin/thermal-engine.bak" },
        { "/vendor/bin/thermal-engine",                "/vendor/bin/thermal-engine.bak" },
        { "/vendor/bin/thermal-engine-v2",             "/vendor/bin/thermal-engine-v2.bak" },
        { "/vendor/bin/hw/android.hardware.thermal-service.qti",
          "/vendor/bin/hw/android.hardware.thermal-service.qti.bak" },
        { nullptr, nullptr },
    };
    return kList;
}

// 把 src 内容复制到 dst(用于 .bak → 目标)。仅在 dst 可写时执行。
inline bool copyFile(const char* src, const char* dst) {
    const int in = ::open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    const int out = ::open(dst, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (out < 0) { ::close(in); return false; }
    char buf[64 * 1024];
    bool ok = true;
    for (;;) {
        const ssize_t n = ::read(in, buf, sizeof(buf));
        if (n == 0) break;
        if (n < 0) { ok = false; break; }
        ssize_t off = 0;
        while (off < n) {
            const ssize_t w = ::write(out, buf + off, static_cast<size_t>(n - off));
            if (w <= 0) { ok = false; break; }
            off += w;
        }
        if (!ok) break;
    }
    ::close(in);
    ::close(out);
    return ok;
}

// 目录是否为空(不存在也算"无内容")。
inline bool dirEmptyOrMissing(const char* path) {
    DIR* d = ::opendir(path);
    if (!d) return true;
    bool empty = true;
    while (struct dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        empty = false;
        break;
    }
    ::closedir(d);
    return empty;
}

// 该机型是否使用这个温控配置目录（目录存在才算"适用"）。
// 关键: 目录本来就不存在 ≠ 被 Scene 清空 —— 不能当成问题项，否则会在不适用机型上误报。
inline bool dirApplicable(const char* path) {
    struct stat st{};
    return path && ::stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// 仅当目录存在且为空时才算"被清空"。
inline bool dirCleared(const char* path) {
    if (!dirApplicable(path)) return false;
    DIR* d = ::opendir(path);
    if (!d) return false;
    bool empty = true;
    while (struct dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        empty = false;
        break;
    }
    ::closedir(d);
    return empty;
}

// ── 判定结果(供自检/日志) ──
struct State {
    int replacedCount = 0;   // 被替空的二进制个数
    int emptyConfigDirs = 0; // 被清空的温控配置目录个数
    int forgedZones = 0;     // emul_temp 可写(可被伪造)的温区个数（该节点只写, 读不到值）
    int clearedProps = 0;    // 不合法的 Scene prop 个数

    // forgedZones 现在是"可写温区数"(风险面, 天然 >0), 不参与 clean 判定;
    // 是否真的被伪造无法读取, 只能靠无条件写 0 兜底。
    bool clean() const {
        return replacedCount == 0 && emptyConfigDirs == 0 && clearedProps == 0;
    }
};

// 扫描当前状态(只读)。返回检测到的"被解除限制"项数。
inline State detect() {
    State s;

    SeenInode seen;
    for (const ReplacedBinary* b = replacedBinaries(); b->path; ++b) {
        if (!exists(b->path)) continue;
        if (!seen.add(b->path)) continue;     // 同一 inode 只算一次
        if (isEmptyFile(b->path)) ++s.replacedCount;
    }

    // Scene 的 other/thermal/service.sh 会 rm 这两处的全部内容; 只有"目录存在但空"才算被清空。
    // 目录本就不存在的机型(如本机 PCS00)不适用, 不计入。
    if (dirCleared("/data/thermal/config")) ++s.emptyConfigDirs;
    if (dirCleared("/data/vendor/thermal")) ++s.emptyConfigDirs;

    // oppo/extreme_gt/service.sh 往每个温区的 emul_temp 写 29500/33000 伪造温度。
    // ⚠ 本机实测: emul_temp 是【只写】节点 —— 写入生效(temp 立即变成写入值),
    //    但 read() 返回空, 无法据此判断"是否已被伪造"。
    //    因此 detect() 只统计"可写温区数"(风险面), 真正的恢复靠无条件写 0(幂等)。
    if (DIR* d = ::opendir("/sys/class/thermal")) {
        while (struct dirent* e = ::readdir(d)) {
            if (std::strncmp(e->d_name, "thermal_zone", 12) != 0) continue;
            std::string p = std::string("/sys/class/thermal/") + e->d_name + "/emul_temp";
            if (::access(p.c_str(), W_OK) == 0) ++s.forgedZones;
        }
        ::closedir(d);
    }
    return s;
}

// 恢复动作: 每个函数返回"是否有实际改动", 全部失败只返回 false, 不抛不 abort。
inline int restoreReplacedBinaries(std::string* detail) {
    int fixed = 0;
    SeenInode seen;
    for (const ReplacedBinary* b = replacedBinaries(); b->path; ++b) {
        if (!exists(b->path)) continue;
        if (!isEmptyFile(b->path)) continue;              // 没被替空
        if (!seen.add(b->path)) continue;                 // 同一 inode 已处理过
        if (!exists(b->bakPath)) continue;                // 没有可用备份
        if (!copyFile(b->bakPath, b->path)) continue;     // 只读分区(如 erofs)写不进
        ::chmod(b->path, 0755);
        ++fixed;
        if (detail) { detail->append("restore "); detail->append(b->path); detail->append("; "); }
    }
    return fixed;
}

// 取消温度模拟: 对所有可写的 emul_temp 无条件写 0。
// 为什么无条件: emul_temp 只写不读(本机内核实测), 无法先判断再决定;
// 而写 0 = "不模拟", 对没被伪造的温区也没有副作用(实测 temp 仍是真实温度)。
inline int clearForgedThermal(std::string* detail) {
    int fixed = 0;
    DIR* d = ::opendir("/sys/class/thermal");
    if (!d) return 0;
    while (struct dirent* e = ::readdir(d)) {
        if (std::strncmp(e->d_name, "thermal_zone", 12) != 0) continue;
        std::string p = std::string("/sys/class/thermal/") + e->d_name + "/emul_temp";
        const int wf = ::open(p.c_str(), O_WRONLY | O_CLOEXEC);
        if (wf < 0) continue;
        const ssize_t w = ::write(wf, "0", 1);
        ::close(wf);
        if (w == 1) ++fixed;
    }
    ::closedir(d);
    if (fixed && detail) { detail->append("emul_temp=0 x"); detail->append(std::to_string(fixed)); detail->append("; "); }
    return fixed;
}

// 清理 Scene 的 /proc/shell-temp 伪造(该节点是 OPPO 的外壳温度注入点)。
// 写 -1 表示"不注入"; 不可写时跳过。
inline bool clearShellTemp(std::string* detail) {
    const char* p = "/proc/shell-temp";
    if (!exists(p)) return false;
    const int fd = ::open(p, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t w = ::write(fd, "-1", 2);
    ::close(fd);
    if (w == 2 && detail) detail->append("shell-temp=-1; ");
    return w == 2;
}

}  // namespace perfguard
}  // namespace kin
