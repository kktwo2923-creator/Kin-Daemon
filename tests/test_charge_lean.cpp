// 充电感知决策的单测。
// 重点两条:
//   1. charge_lean 为空(默认)时, 新实现必须与旧实现【逐位一致】—— 用一份旧逻辑在本文件里对照跑全网格;
//   2. charge_lean="saver" 只能改"充电+亮屏+凉"这一条, 护温/息屏两条安全分支必须不变。
#include "ChargeAware.hpp"
#include <cstdio>
#include <algorithm>

namespace {
int fails = 0;
void eq(int got, int want, const char* what) {
    if (got == want) return;
    std::printf("FAIL %s: got %d want %d\n", what, got, want);
    ++fails;
}
int mini(int a, int b) { return a < b ? a : b; }
int maxi(int a, int b) { return a > b ? a : b; }

// 旧实现(asb_smart_apply_charge_aware)的等价拷贝, 只用于对照。
int legacy(int alpha, bool charging, int screenOn, int battDc, int powerW,
           bool nightOv, bool lowbatOv, bool vetoFlag) {
    if (!charging) return alpha;
    if (battDc <= 0) return alpha;
    int warn = 390;
    if (powerW >= 33) warn -= 10;
    if (battDc >= 415) return maxi(alpha, 800);
    if (screenOn == 0) return maxi(alpha, 850);
    if (battDc < warn && !nightOv && !lowbatOv && !vetoFlag) return mini(alpha, 450);
    return alpha;
}
}  // namespace

int main() {
    const int alphas[] = {-200, -1, 0, 100, 449, 450, 451, 650, 800, 1000, 1200};
    const int temps[]  = {-1, 0, 300, 389, 390, 395, 414, 415, 420};
    const int powers[] = {0, 20, 32, 33, 50};
    const int pops[]   = {0, 1};

    // ── 1. 默认(空/空指针/未知字符串)必须与旧实现完全一致 ──
    const char* defaults[] = {"", nullptr, "off", "performance"};
    for (const char* lean : defaults) {
        for (int a : alphas)
            for (int t : temps)
                for (int p : powers)
                    for (int scr : pops)
                        for (int flags = 0; flags < 8; ++flags) {
                            const bool night = flags & 1, low = flags & 2, veto = flags & 4;
                            for (int ch = 0; ch <= 1; ++ch) {
                                const int want = legacy(a, ch != 0, scr, t, p, night, low, veto);
                                const int got = kin::chargeAwareAlpha(a, ch != 0, scr, t, p, lean, night, low, veto);
                                if (got != want) {
                                    std::printf("FAIL default grid lean=%s a=%d t=%d p=%d scr=%d f=%d ch=%d: got %d want %d\n",
                                                lean ? lean : "(null)", a, t, p, scr, flags, ch, got, want);
                                    ++fails;
                                }
                            }
                        }
    }

    // ── 2. saver: 只影响"亮屏+凉+无覆盖"这一条 ──
    // 典型: 700 在默认下被压到 450; saver 保留 700。
    eq(kin::chargeAwareAlpha(700, true, 1, 320, 20, "saver", false, false, false), 700, "saver keeps alpha");
    eq(kin::chargeAwareAlpha(700, true, 1, 320, 20, "", false, false, false), 450, "default caps 450");
    // 本来就是 400(比 450 更偏性能, 离省电端更远): 默认不抬, saver 也不抬。
    eq(kin::chargeAwareAlpha(400, true, 1, 320, 20, "", false, false, false), 400, "default no raise");
    eq(kin::chargeAwareAlpha(400, true, 1, 320, 20, "saver", false, false, false), 400, "saver no raise");
    // 安全分支: 护温 800 / 息屏 850, saver 必须一致。
    eq(kin::chargeAwareAlpha(500, true, 1, 420, 20, "saver", false, false, false), 800, "saver hot 800");
    eq(kin::chargeAwareAlpha(900, true, 1, 420, 20, "saver", false, false, false), 900, "saver hot keep 900");
    eq(kin::chargeAwareAlpha(500, true, 0, 320, 20, "saver", false, false, false), 850, "saver screen-off 850");
    // 覆盖层(night/lowbat/veto)在 saver 下也不再需要"压 450", 但也不改变 alpha。
    eq(kin::chargeAwareAlpha(700, true, 1, 320, 20, "saver", true, false, false), 700, "saver night");
    eq(kin::chargeAwareAlpha(700, true, 1, 320, 20, "", true, false, false), 700, "default night skips assist");
    // 不充电 / 读不到温度: saver 与默认都原样返回。
    eq(kin::chargeAwareAlpha(700, false, 1, 320, 20, "saver", false, false, false), 700, "saver not charging");
    eq(kin::chargeAwareAlpha(700, true, 1, 0, 20, "saver", false, false, false), 700, "saver no temp");
    // 超快充下调 warn: 39.5℃ + 33W → 阈值 38.0, 不再算凉。
    eq(kin::chargeAwareAlpha(700, true, 1, 385, 33, "", false, false, false), 700, "super power no assist");
    eq(kin::chargeAwareAlpha(700, true, 1, 385, 32, "", false, false, false), 450, "normal power assist");

    if (fails == 0) {
        std::printf("OK charge_lean: all cases passed\n");
        return 0;
    }
    std::printf("FAILED: %d case(s)\n", fails);
    return 1;
}
