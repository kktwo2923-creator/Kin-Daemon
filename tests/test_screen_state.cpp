#include "ScreenState.hpp"
#include <cstdio>
using kin::PanelReading;

int main() {
    // 1) 折叠屏核心场景: 内屏灭(0)、外屏亮(2200) → 整机必须判"亮"
    {
        PanelReading p[2];
        p[0].brightness = 0;      p[0].hasBlPower = true; p[0].blPower = 4;   // 内屏断电
        p[1].brightness = 2200;   p[1].hasBlPower = true; p[1].blPower = 0;   // 外屏点亮
        if (kin::screenOnFromPanels(p, 2) != 1) { std::puts("FAIL 1: 外屏亮应判亮屏(旧实现会误判息屏)"); return 1; }
    }
    // 2) 反向: 外屏灭、内屏亮 → 同样判亮
    {
        PanelReading p[2];
        p[0].brightness = 2200; p[0].hasBlPower = true; p[0].blPower = 0;
        p[1].brightness = 0;    p[1].hasBlPower = true; p[1].blPower = 4;
        if (kin::screenOnFromPanels(p, 2) != 1) { std::puts("FAIL 2: 内屏亮应判亮屏"); return 2; }
    }
    // 3) 折起来合盖: 两块都灭 → 判灭
    {
        PanelReading p[2];
        p[0].brightness = 0; p[0].hasBlPower = true; p[0].blPower = 4;
        p[1].brightness = 0; p[1].hasBlPower = true; p[1].blPower = 4;
        if (kin::screenOnFromPanels(p, 2) != 0) { std::puts("FAIL 3: 双屏皆灭应判息屏"); return 3; }
    }
    // 4) 只有一个节点可读(另一块面板节点被摘掉) → 以可读的那个为准
    {
        PanelReading p[2];
        p[0].brightness = -1;                        // 读失败
        p[1].brightness = 1500; p[1].hasBlPower = false;
        if (kin::screenOnFromPanels(p, 2) != 1) { std::puts("FAIL 4: 单可读面板亮应判亮屏"); return 4; }
    }
    // 5) 全部读失败 → 未知(-1)，触发上层重新探测(不能当成灭屏)
    {
        PanelReading p[2];
        p[0].brightness = -1; p[1].brightness = -1;
        if (kin::screenOnFromPanels(p, 2) != -1) { std::puts("FAIL 5: 全不可读应为未知"); return 5; }
    }
    // 6) 亮度未清零但 bl_power 已断电 → 判灭（熄屏残留值的机器）
    {
        PanelReading p[1];
        p[0].brightness = 2117; p[0].hasBlPower = true; p[0].blPower = 4;
        if (kin::screenOnFromPanels(p, 1) != 0) { std::puts("FAIL 6: bl_power=断电应判息屏"); return 6; }
    }
    // 7) 无 bl_power 节点的机型：只看亮度
    {
        PanelReading p[1];
        p[0].brightness = 2117; p[0].hasBlPower = false;
        if (kin::screenOnFromPanels(p, 1) != 1) { std::puts("FAIL 7: 无bl_power时应看亮度"); return 7; }
    }
    // 8) dpms 兜底
    if (kin::screenOnFromDpms("On\n")  != 1) { std::puts("FAIL 8a: dpms On");  return 8; }
    if (kin::screenOnFromDpms("Off\n") != 0) { std::puts("FAIL 8b: dpms Off"); return 9; }
    if (kin::screenOnFromDpms("")      != -1) { std::puts("FAIL 8c: dpms 空应为未知"); return 10; }

    std::puts("PASS screen state: 折叠屏多面板/单面板/bl_power门控/dpms兜底");
    return 0;
}
