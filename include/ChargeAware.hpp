#pragma once
// 充电感知(移植 ASB asb_smart_apply_charge_aware)的纯决策层。
//
// 抽出来的原因: 原实现直接读 /sys 的电池温度/电压, 无法在 host 上单测。
// 这里只做"给定读数 → alpha"的纯计算, 读文件留在 AutoMode::applyChargeAware。
//
// 语义(与旧实现逐位一致, charge_lean 为空时):
//   充电 + 电池烫(≥41.5℃)      → alpha 至少 800(护温, 不让省电策略在充电发热时继续压性能)
//   充电 + 息屏                → alpha 至少 850(满速充, 息屏不做无谓的省电延迟)
//   充电 + 亮屏 + 电池不烫      → alpha 封顶 450(去掉省电带来的延迟, 充电时不缺电)
//   其余                        → 原样返回
//
// 新增 charge_lean="saver"(充电时也省电):
//   跳过最后一条"封顶 450", 保留护温与满速充两条安全分支。
#include <cstring>

namespace kin {

namespace chg {
inline constexpr int kHotDc          = 415;   // 电池 ≥41.5℃ 视为烫
inline constexpr int kWarnDc         = 390;   // 电池 ≥39.0℃ 视为偏热
inline constexpr int kSuperWarnBias  = 10;    // 超快充(≥33W)时偏热阈值下调 1℃
inline constexpr int kCoolAlpha      = 850;   // 充电+息屏: 至少这么省
inline constexpr int kHotAlpha       = 800;   // 充电+电池烫: 至少这么省
inline constexpr int kAssistMax      = 450;   // 充电+亮屏+凉: 封顶(朝均衡)
inline constexpr int kSuperW          = 33;    // 超快充功率(W)
}  // namespace chg

// lean: 配置 Function.AutoMode.charge_lean; nullptr/空/"saver" 之外的字符串都按默认处理。
// 返回新的有效 alpha(越大越省电)。
inline int chargeAwareAlpha(int alpha, bool charging, int screenOn, int battDc, int powerW,
                            const char* lean, bool nightOv, bool lowbatOv, bool vetoFlag) {
    if (!charging) return alpha;
    if (battDc <= 0) return alpha;             // 读不到电池温度 → 不猜
    const bool saver = lean != nullptr && std::strcmp(lean, "saver") == 0;
    int warn = chg::kWarnDc;
    if (powerW >= chg::kSuperW) warn -= chg::kSuperWarnBias;
    // 安全分支优先: 过热护温 / 息屏满速充, saver 也不能跳过。
    if (battDc >= chg::kHotDc) return alpha > chg::kHotAlpha ? alpha : chg::kHotAlpha;
    if (screenOn == 0)          return alpha > chg::kCoolAlpha ? alpha : chg::kCoolAlpha;
    // 充电+亮屏+凉: 默认把 alpha 压到 450(更流畅); saver 保留学习值(更省电)。
    if (!saver && battDc < warn && !nightOv && !lowbatOv && !vetoFlag)
        return alpha < chg::kAssistMax ? alpha : chg::kAssistMax;
    return alpha;
}

}  // namespace kin
