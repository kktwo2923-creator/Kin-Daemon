// Kin SoC 适配层 (HAL)
//
// 把所有"机型 / 平台相关"的 sysfs 路径与参考常量集中到这一个文件 —— 适配新平台
// (MTK / 其它骁龙)只需在这里增改候选项, 不必动 AutoMode / AutoFsm 里的算法逻辑。
//
// 设计约定:
//   - 路径一律给"候选列表"(nullptr 结尾), 运行时逐个探测、命中即用 —— 所以为不同平台多写
//     几个候选路径是安全的(读不到自动跳过)。新增 MTK 节点直接往对应数组里加即可。
//   - 默认值面向高通骁龙(8 Elite Gen5 / SM8650 系)。
//   - 遍历惯例: for (const char* const* pp = Soc::kXxx; *pp; ++pp) { const char* p = *pp; ... }
#pragma once
#include <cctype>
#include <cstring>

namespace Soc {

    // ── CPU 频率参考(asb_bounds_scale 缩放基准; 运行时再按本机 cpuinfo_max_freq 缩放) ──
    inline constexpr int REF_HWMAX_LITTLE = 2035200;   // 小核簇参考最大频(kHz, SM8650)
    inline constexpr int REF_HWMAX_BIG    = 3302400;   // 大核簇参考最大频(kHz, SM8650)

    // ── 帧源: measured_fps(高通 SDE CRTC 为主; MTK 可在此加对应节点) ──
    inline constexpr const char* const kMeasuredFps[] = {
        "/sys/class/drm/sde-crtc-0/measured_fps",
        "/sys/class/graphics/fb0/measured_fps",
        "/sys/class/drm/sde-crtc-1/measured_fps",
        "/sys/class/drm/card0-DSI-1/measured_fps",
        nullptr,
    };

    // ── GPU 占用% ──
    inline constexpr const char* const kGpuBusy[] = {
        "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage",
        "/sys/class/kgsl/kgsl-3d0/devfreq/gpu_load",
        nullptr,
    };

    // ── 电池放电电流(绝对值, 单位运行时自适配 µA/mA) ──
    inline constexpr const char* const kCurrentNow[] = {
        "/sys/class/power_supply/battery/current_now",
        "/sys/class/power_supply/bms/current_now",
        nullptr,
    };

    // ── 屏幕背光(判亮/灭) ──
    // 注意: 折叠屏内外两块面板各有独立 backlight 设备, 不能只取第一个可读节点并缓存 ——
    // 详见 include/ScreenState.hpp 的说明。这里只列"单个候选面板"的目录, 由 ScreenState
    // 的多面板汇总逻辑决定最终亮/灭。
    // panel0/panel1/panel2 = 折叠屏的内屏/外屏/副屏(按 OEM 命名习惯);
    // lcd-backlight / backlight = 传统单面板机型; dpms 由 ScreenState 兜底。
    inline constexpr const char* const kScreenBacklightDirs[] = {
        "/sys/class/backlight/panel0-backlight",
        "/sys/class/backlight/panel1-backlight",
        "/sys/class/backlight/panel2-backlight",
        "/sys/class/leds/lcd-backlight",
        "/sys/class/backlight/backlight",
        nullptr,
    };

    // DRM 连接器的 dpms 节点(某些机型没有 backlight 设备, 只有 DRM):
    // 读到的文本是 "On"/"Off"。
    inline constexpr const char* const kScreenDpms[] = {
        "/sys/class/drm/card0-DSI-1/dpms",
        "/sys/class/drm/card0-DSI-0/dpms",
        "/sys/class/drm/card0-DSI-2/dpms",
        nullptr,
    };

    // 兼容旧名(仍被其它代码引用时的编译期别名)。首项保持与原语义一致。
    inline constexpr const char* const kScreenBacklight[] = {
        "/sys/class/backlight/panel0-backlight/brightness",
        "/sys/class/leds/lcd-backlight/brightness",
        "/sys/class/backlight/backlight/brightness",
        nullptr,
    };

    // ── 厂商强制频率上限(headroom / anti-clamp 用); 高通 msm_performance ──
    // 单一节点(非候选列表); 不可用时 headroom 信号自动旁路。MTK 暂无等价节点。
    inline constexpr const char* kVendorFreqCap =
        "/sys/kernel/msm_performance/parameters/cpu_max_freq";

    // ── CPU 温度传感器类型关键字(匹配 /sys/class/thermal/*/type, 小写) ──
    inline constexpr int kCpuThermalZoneLimit = 128;  // thermal_zone0..127（编号可稀疏）
    inline constexpr int kCpuThermalCapacity = 24;
    inline constexpr const char* const kThermalKeywords[] = {
        "cpu", "apc", "silver", "gold", "prime", "cpuss", nullptr,
    };

    // cpu-hw-trip-0 等上报的是触发阈值，不是实测温度。只认独立 trip 标记（可带序号），
    // 不按温度值、zone 编号或 Android 的内核调温开关 mode 排除真实 CPU 读数。
    inline bool thermalTripType(const char* typeLc) {
        for (auto p = typeLc; (p = std::strstr(p, "trip")); p += 4) {
            if (p != typeLc && std::isalnum(static_cast<unsigned char>(p[-1]))) continue;
            const char* end = p + 4;
            while (*end >= '0' && *end <= '9') ++end;
            if (!std::isalnum(static_cast<unsigned char>(*end))) return true;
        }
        return false;
    }

    // 只有候选数量超过容量时才影响取舍；采样仍以实际读数为准，不作机型推断。
    // 优先保留天玑 cpu-big-* 和常见骁龙 prime/gold 温区；APC/CPUSS 等仍是有效后备。
    inline int cpuThermalPriority(const char* typeLc) {
        if (thermalTripType(typeLc)) return -1;
        if (std::strstr(typeLc, "prime") || std::strstr(typeLc, "cpu-big")) return 2;
        if (std::strstr(typeLc, "gold")) return 1;
        for (const char* keyword : kThermalKeywords) {
            if (!keyword) break;
            if (std::strstr(typeLc, keyword)) return 0;
        }
        return -1;
    }

    // ── 皮肤/外壳温度传感器优先级(忠实 ASB v59 asb_metrics.h 的五级梯) ──
    // 返回 >0 表示是皮肤类传感器, 数值越小越优先(择一最佳物理外壳 zone); 0=非皮肤。
    // 关键: 物理外壳 shell_*(prio 1-3)优先于功率模型算出的【虚拟】皮肤 skin-virt/skin-msm(prio 4);
    // 虚拟皮肤常跟随结温、不可信, 仅在无物理外壳时兜底。不与 CPU 结温关键字(上)重叠。
    inline int skinThermalPriority(const char* type_lc) {
        if (!type_lc || !*type_lc) return 0;
        if (strcmp(type_lc, "shell_frame") == 0) return 1;
        if (strcmp(type_lc, "shell_front") == 0 || strcmp(type_lc, "shell_back") == 0) return 2;
        if (strstr(type_lc, "shell_")) return 3;
        if (strstr(type_lc, "skin-virt") || strstr(type_lc, "skin-msm")) return 4;
        if (strcmp(type_lc, "skin") == 0 || strstr(type_lc, "back-therm")) return 5;
        return 0;
    }

}  // namespace Soc
