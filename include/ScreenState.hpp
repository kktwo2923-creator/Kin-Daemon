// 屏幕亮/灭判定的纯逻辑层(折叠屏安全)
//
// 为什么单独抽出来:
//   1) 折叠屏有【内外两块面板】, 各自一个 backlight 设备(panel0/panel1-backlight)。
//      旧实现只挑"第一个能读的节点"并永久缓存 —— 若缓存的是内屏, 用户把手机折起来用外屏时
//      内屏亮度为 0, 守护就会把"正在使用中的手机"判成息屏, 进而压频/进深闲: 表现就是
//      "折叠屏亮屏息屏识别失败"。
//      正确语义: 任一面板亮 = 整机亮屏; 全部可读且都为 0 才判灭屏。
//   2) 反方向: 某些 ROM 在合盖时会把不用的面板节点整个摘掉, 只读缓存节点会一直失败返回 -1
//      (调用方按"非息屏"处理), 于是永远进不了息屏档; 因此"全部读失败"必须触发重新探测。
//   3) 亮度节点可能"熄屏仍保留最后一次值"(未清零), 单看亮度会误判为亮屏;
//      若同一设备提供 bl_power(FB blank 状态: 0=UNBLANK), 用它做门控更可靠。
//
// 纯函数, 无 IO, 便于单测(宿主侧 ctest 直接跑)。
#pragma once
#include <cstring>

namespace kin {

// 单块面板的读数。约定: brightness < 0 表示"该节点读失败/不存在"。
struct PanelReading {
    long brightness = -1;
    long blPower = -1;      // < 0 表示该设备没有 bl_power 节点
    bool hasBlPower = false;
};

// 面板是否点亮。
// bl_power 语义(linux/fb.h): 0=FB_BLANK_UNBLANK(点亮), 1/2/3=挂起, 4=FB_BLANK_POWERDOWN(断电)。
inline bool panelLit(const PanelReading& r) noexcept {
    if (r.brightness <= 0) return false;
    if (r.hasBlPower && r.blPower != 0) return false;
    return true;
}

// 汇总判定: 1=亮 0=灭 -1=未知。
// 折叠屏关键: 任一可读面板点亮即为"亮屏"(内屏灭不代表整机灭)。
inline int screenOnFromPanels(const PanelReading* p, int n) noexcept {
    if (!p || n <= 0) return -1;
    bool anyReadable = false;
    for (int i = 0; i < n; ++i) {
        if (p[i].brightness < 0) continue;   // 读失败的面板不参与
        anyReadable = true;
        if (panelLit(p[i])) return 1;        // 任一面板亮 → 整机亮屏
    }
    return anyReadable ? 0 : -1;             // 全不可读 → 未知(触发重探测)
}

// 兜底: 没有 backlight 设备时读 DRM 连接器的 dpms 文本("On"/"Off"/其它)。
inline int screenOnFromDpms(const char* text) noexcept {
    if (!text || !*text) return -1;
    if (std::strncmp(text, "On", 2) == 0) return 1;
    if (std::strncmp(text, "Off", 3) == 0) return 0;
    return -1;
}

}  // namespace kin
