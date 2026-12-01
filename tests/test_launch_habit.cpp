// LaunchHabit 的单测。
//
// 这是"学不出来就别猜"的模块: 断言的核心不是统计量多准, 而是
//   · 样本不足 / 数据脏时一律返回 0(调用方沿用固定预留, 不会因为学习模块而变差);
//   · 学出来以后也不许被单次异常启动顶到 3000ms 上限(否则每次切应用都白烧电);
//   · 环覆盖、过期修剪这些"数据管理"路径不能把老样本留在里面慢慢发酵。
// 每个 expect* 都计数, 末尾打印总数; 有任何一条失败就以非 0 退出。
#include "LaunchHabit.hpp"

#include <cstdio>
#include <initializer_list>

namespace {

int g_checks = 0;
int g_failed = 0;

bool expectU(unsigned got, unsigned want, const char* what) {
    ++g_checks;
    if (got == want) return true;
    ++g_failed;
    std::printf("FAIL %s: got %u want %u\n", what, got, want);
    return false;
}

bool expectI(int got, int want, const char* what) {
    ++g_checks;
    if (got == want) return true;
    ++g_failed;
    std::printf("FAIL %s: got %d want %d\n", what, got, want);
    return false;
}

bool expectB(bool got, bool want, const char* what) {
    ++g_checks;
    if (got == want) return true;
    ++g_failed;
    std::printf("FAIL %s: got %s want %s\n", what, got ? "true" : "false",
                want ? "true" : "false");
    return false;
}

// 依次入环, 时间戳从 t0 开始每条 +1s(单调递增 = 真实调用顺序)。
void fill(kin::LaunchHabit& h, std::initializer_list<unsigned> v, long t0 = 1'000'000L) {
    long t = t0;
    for (unsigned ms : v) {
        h.add(ms, t);
        ++t;
    }
}

constexpr unsigned kMaxReserve = kin::LaunchHabit::kMaxReserveMs;

// ---------------------------------------------------------------- 空状态 / clear
void test_empty_and_clear() {
    kin::LaunchHabit h;
    expectI(h.count(), 0, "empty: count");
    expectB(h.valid(), false, "empty: valid");
    expectU(h.medianMs(), 0, "empty: median");
    expectU(h.p90Ms(), 0, "empty: p90");
    expectU(h.reservedMs(), 0, "empty: reserved");

    // clear() 之后必须回到与新建对象完全一致的状态(不能残留 n_ 或旧值)。
    fill(h, {100, 200, 300, 400, 500});
    expectI(h.count(), 5, "pre-clear: count");
    h.clear();
    expectI(h.count(), 0, "clear: count");
    expectB(h.valid(), false, "clear: valid");
    expectU(h.medianMs(), 0, "clear: median");
    expectU(h.p90Ms(), 0, "clear: p90");
    expectU(h.reservedMs(), 0, "clear: reserved");
}

// ---------------------------------------------------------------- 样本不足 / valid 阈值
void test_insufficient_and_valid_threshold() {
    kin::LaunchHabit one;
    one.add(120, 1000);
    expectI(one.count(), 1, "1 sample: count");
    expectB(one.valid(), false, "1 sample: invalid");
    expectU(one.medianMs(), 120, "1 sample: median");
    expectU(one.p90Ms(), 120, "1 sample: p90");
    expectU(one.reservedMs(), 0, "1 sample: reserved is 0 while invalid");

    kin::LaunchHabit three;
    fill(three, {100, 200, 300});
    expectI(three.count(), 3, "3 samples: count");
    expectB(three.valid(), false, "3 samples: invalid (< kMinSamples)");
    expectU(three.medianMs(), 200, "3 samples: median still computed");
    expectU(three.p90Ms(), 300, "3 samples: p90 still computed");
    expectU(three.reservedMs(), 0, "3 samples: reserved must stay 0");

    // 阈值是硬边界: 第 4 条样本一到就必须 valid。
    kin::LaunchHabit four;
    fill(four, {100, 200, 300});
    expectB(four.valid(), false, "threshold: 3 invalid");
    four.add(400, 2'000'000L);
    expectB(four.valid(), true, "threshold: 4 valid");
    expectI(four.count(), 4, "threshold: count 4");
    expectU(four.medianMs(), 250, "threshold: median(200,300)");
    expectU(four.p90Ms(), 400, "threshold: p90 = max of 4");
    expectU(four.reservedMs(), 400, "threshold: reserved = p90 (no guard trip)");
}

// ---------------------------------------------------------------- median 奇偶
void test_median_parity() {
    {   // 奇数
        kin::LaunchHabit h; fill(h, {10, 20, 30});
        expectU(h.medianMs(), 20, "median odd 3");
    }
    {
        kin::LaunchHabit h; fill(h, {1, 2, 3, 4, 5});
        expectU(h.medianMs(), 3, "median odd 5");
    }
    {   // 乱序输入也必须按值算, 不能按插入顺序
        kin::LaunchHabit h; fill(h, {30, 10, 20});
        expectU(h.medianMs(), 20, "median odd unsorted");
    }
    {   // 偶数: 中间两个的平均, 向下取整(1.5 -> 1)
        kin::LaunchHabit h; fill(h, {1, 2});
        expectU(h.medianMs(), 1, "median even floor(1,2)");
    }
    {
        kin::LaunchHabit h; fill(h, {10, 20});
        expectU(h.medianMs(), 15, "median even exact(10,20)");
    }
    {
        kin::LaunchHabit h; fill(h, {1, 2, 3, 4});
        expectU(h.medianMs(), 2, "median even floor(2+3)/2");
    }
    {
        kin::LaunchHabit h; fill(h, {4, 1, 3, 2});
        expectU(h.medianMs(), 2, "median even unsorted");
    }
    {   // 偶数且中间两值相同
        kin::LaunchHabit h; fill(h, {7, 7, 7, 7});
        expectU(h.medianMs(), 7, "median even all equal");
    }
}

// ---------------------------------------------------------------- p90 索引边界
// 索引 = ceil(0.9n)-1, 即 1->0 2->1 3->2 4->3 5->4 10->8 24->21。
// 这里每条样本都是 100 的倍数, 索引差一格会立刻表现为不同的数值。
void test_p90_index_boundaries() {
    {   // n=1 -> idx 0
        kin::LaunchHabit h; fill(h, {500});
        expectU(h.p90Ms(), 500, "p90 n=1 idx0");
    }
    {   // n=2 -> idx 1 (最大值, 不是 idx 0)
        kin::LaunchHabit h; fill(h, {100, 900});
        expectU(h.p90Ms(), 900, "p90 n=2 idx1");
    }
    {   // n=3 -> idx 2
        kin::LaunchHabit h; fill(h, {100, 700, 800});
        expectU(h.p90Ms(), 800, "p90 n=3 idx2");
    }
    {   // n=4 -> idx 3 (ceil(3.6)=4 -> 3)
        kin::LaunchHabit h; fill(h, {100, 200, 300, 400});
        expectU(h.p90Ms(), 400, "p90 n=4 idx3");
    }
    {   // n=5 -> idx 4 (ceil(4.5)=5 -> 4)
        kin::LaunchHabit h; fill(h, {100, 200, 300, 400, 500});
        expectU(h.p90Ms(), 500, "p90 n=5 idx4");
    }
    {   // n=10 -> idx 8 (ceil(9)=9 -> 8): 必须跳过 idx 9 的 1000
        kin::LaunchHabit h;
        fill(h, {100, 200, 300, 400, 500, 600, 700, 800, 900, 1000});
        expectU(h.p90Ms(), 900, "p90 n=10 idx8 not idx9");
        expectU(h.medianMs(), 550, "median n=10");
    }
    {   // n=24 -> idx 21 (ceil(21.6)=22 -> 21): 2200 而不是 2400
        kin::LaunchHabit h;
        for (unsigned i = 1; i <= 24; ++i) h.add(i * 100u, 1000 + static_cast<long>(i));
        expectI(h.count(), 24, "p90 n=24: count");
        expectU(h.p90Ms(), 2200, "p90 n=24 idx21 not idx23");
        expectU(h.medianMs(), 1250, "median n=24 floor(1200+1300)/2");
    }
}

// ---------------------------------------------------------------- 非法 ms 忽略
void test_invalid_ms_ignored() {
    kin::LaunchHabit h;
    h.add(0, 1000);                                  // 没测到 -> 忽略
    expectI(h.count(), 0, "ms=0 ignored");
    h.add(60'001, 1001);                             // 超过 1 分钟 -> 视为"没热起来", 忽略
    expectI(h.count(), 0, "ms=60001 ignored");
    h.add(4'294'967'295u, 1002);                     // 溢出级的脏值也走同一条上限规则
    expectI(h.count(), 0, "huge ms ignored");

    h.add(60'000, 1003);                             // 边界: 正好 60000 收
    expectI(h.count(), 1, "ms=60000 accepted");
    h.add(1, 1004);                                  // 边界: 1 收
    expectI(h.count(), 2, "ms=1 accepted");

    h.add(0, 1005);                                  // 已有样本时忽略也不能扰动已有数据
    h.add(60'001, 1006);
    expectI(h.count(), 2, "ignored adds keep count");
    expectU(h.medianMs(), 30'000, "ignored adds keep median floor((1+60000)/2)");
    expectU(h.p90Ms(), 60'000, "ignored adds keep p90 = max of 2");
}

// ---------------------------------------------------------------- ring 覆盖
void test_ring_overwrite() {
    {   // 满 24 后再加: 覆盖 ts 最旧(ts 单调时 = 最早插入的那条)
        kin::LaunchHabit h;
        for (unsigned i = 1; i <= 24; ++i) h.add(i * 100u, 1000 + static_cast<long>(i));
        expectI(h.count(), 24, "ring: full at kMaxSamples");
        h.add(9999, 2000);                           // 容量不涨, 覆盖最旧(ms=100)
        expectI(h.count(), 24, "ring: still 24 after overwrite");
        // 若覆盖的是最新那条, median 会是 1250; 覆盖最旧才是 1350。
        expectU(h.medianMs(), 1350, "ring: evicted the oldest, not the newest");
        // 9999 落在 idx23, 因此 idx21 的 p90 不受它影响。
        expectU(h.p90Ms(), 2300, "ring: p90 index unaffected by the new sample");

        h.add(8888, 2001);
        h.add(7777, 2002);
        expectI(h.count(), 24, "ring: capacity stable over many overwrites");
        // 再覆盖两条最旧(ms=200,300): 剩余 {400..2400 (21 条), 7777, 8888, 9999}
        // idx0..20 是 400..2400, idx21..23 是三条新样本 -> p90(idx21) = 7777, median = 1550。
        expectU(h.p90Ms(), 7777, "ring: p90 idx21 after three overwrites");
        expectU(h.medianMs(), 1550, "ring: median after three overwrites");
    }
    {   // ts 乱序: 必须按 ts 找最旧, 而不是按下标 0
        kin::LaunchHabit h;
        for (int i = 0; i < 24; ++i) h.add(static_cast<unsigned>(i + 1), 1000 - i);
        // 此时下标 23 的 ms=24 (ts=977) 才是最旧的。
        expectI(h.count(), 24, "ring unsorted ts: full");
        h.add(9999, 2000);
        expectI(h.count(), 24, "ring unsorted ts: count");
        // 覆盖 ms=24 后集合 {1..23, 9999} -> median 12; 若误覆盖下标 0 会是 13。
        expectU(h.medianMs(), 12, "ring: picks min-ts slot, not slot 0");
        expectU(h.p90Ms(), 22, "ring: p90 idx21 of {1..23,9999}");
    }
    {   // ts 全相同(平票): 确定行为 = 覆盖下标最小的槽位, 结果可重复
        kin::LaunchHabit h;
        for (unsigned i = 1; i <= 24; ++i) h.add(i, 500);
        h.add(9999, 500);
        expectI(h.count(), 24, "ring tie ts: count");
        expectU(h.medianMs(), 13, "ring tie ts: deterministic slot 0 eviction");
        expectU(h.p90Ms(), 23, "ring tie ts: p90 idx21 of {2..24,9999}");
    }
}

// ---------------------------------------------------------------- prune
void test_prune() {
    const long now = 10'000'000L;
    const long age = kin::LaunchHabit::kMaxAgeSec;
    kin::LaunchHabit h;
    h.add(100, now);              // age 0        -> 留
    h.add(200, now - age);        // age == 上限  -> 留(条件是严格大于)
    h.add(300, now - age - 1);    // age 超 1 秒  -> 删
    h.add(400, now + 1);          // ts 在将来    -> 删
    h.add(500, now - 1);          // age 1        -> 留
    h.add(600, now - 2);          // age 2        -> 留
    expectI(h.count(), 6, "prune: all present before prune");
    h.prune(now);
    expectI(h.count(), 4, "prune: expired and future samples dropped");
    expectU(h.medianMs(), 350, "prune: median of survivors {100,200,500,600}");
    expectU(h.p90Ms(), 600, "prune: p90 of survivors");
    expectU(h.reservedMs(), 600, "prune: reserved after prune");

    // 幂等: 同一 now 再 prune 一次不能继续删。
    h.prune(now);
    expectI(h.count(), 4, "prune: idempotent");

    // 空环 prune 是安全的 no-op。
    kin::LaunchHabit empty;
    empty.prune(now);
    expectI(empty.count(), 0, "prune: empty ring no-op");
    expectU(empty.reservedMs(), 0, "prune: empty ring reserved 0");

    // 全部过期 -> 回到空状态, 不能靠 old sample 继续 valid。
    kin::LaunchHabit allOld;
    allOld.add(100, 0);
    allOld.add(200, 1);
    expectB(allOld.valid(), false, "prune: 2 samples still invalid");
    allOld.prune(age + 2);        // 两条都过期
    expectI(allOld.count(), 0, "prune: everything expired");
    expectB(allOld.valid(), false, "prune: invalid after full expiry");
    expectU(allOld.medianMs(), 0, "prune: median 0 after full expiry");
    expectU(allOld.p90Ms(), 0, "prune: p90 0 after full expiry");

    // 时钟回拨: 环里全是"未来"样本时必须整环形同作废, 不能靠它们给预留。
    kin::LaunchHabit future;
    future.add(100, 5000);
    future.add(200, 5001);
    future.add(300, 5002);
    future.add(400, 5003);
    expectB(future.valid(), true, "prune future: valid before prune");
    future.prune(4999);
    expectI(future.count(), 0, "prune future: clock rollback drops all");
    expectU(future.reservedMs(), 0, "prune future: reserved 0 after rollback");

    // 压紧(删中间那条)后统计量必须基于剩余样本重算。
    const long base = 2'000'000L;
    kin::LaunchHabit compact;
    compact.add(100, base - age - 10);   // 过期, 在中间位置被删
    compact.add(200, base - 3000);
    compact.add(300, base - 2000);
    compact.add(400, base - 1000);
    compact.add(500, base);
    expectI(compact.count(), 5, "prune compact: before");
    compact.prune(base);
    expectI(compact.count(), 4, "prune compact: after");
    expectU(compact.medianMs(), 350, "prune compact: median {200,300,400,500}");
    expectU(compact.p90Ms(), 500, "prune compact: p90 = idx3");
    expectU(compact.reservedMs(), 500, "prune compact: reserved");

    // prune 之后再采样仍然正常(环没被 prune 破坏)。
    compact.add(700, base + 1);
    expectI(compact.count(), 5, "prune compact: add after prune");
    expectU(compact.p90Ms(), 700, "prune compact: p90 after post-prune add");
}

// ---------------------------------------------------------------- reserved 的 clamp
void test_reserved_clamp() {
    // 全 60000: p90 顶到 60000, 必须被压到 3000。
    {
        kin::LaunchHabit h; fill(h, {60'000, 60'000, 60'000, 60'000});
        expectU(h.medianMs(), 60'000, "clamp: median 60000");
        expectU(h.p90Ms(), 60'000, "clamp: p90 60000");
        expectU(h.reservedMs(), kMaxReserve, "clamp: 60000 -> 3000");
    }
    {
        kin::LaunchHabit h;
        for (int i = 0; i < 12; ++i) h.add(60'000, 1000 + i);
        expectU(h.reservedMs(), kMaxReserve, "clamp: 12x60000 -> 3000");
    }
    // 刚好命中上限与上限两侧。
    {
        kin::LaunchHabit h;
        for (int i = 0; i < 8; ++i) h.add(3'000, 1000 + i);
        expectU(h.reservedMs(), 3'000, "clamp: exactly 3000 stays 3000");
    }
    {
        kin::LaunchHabit h;
        for (int i = 0; i < 8; ++i) h.add(3'001, 1000 + i);
        expectU(h.reservedMs(), kMaxReserve, "clamp: 3001 -> 3000");
    }
    {
        kin::LaunchHabit h;
        for (int i = 0; i < 8; ++i) h.add(2'999, 1000 + i);
        expectU(h.reservedMs(), 2'999, "clamp: 2999 untouched");
    }
    {   // 上界但不触发保护: median 大, 2*median 远大于 clamp 后的 p90
        kin::LaunchHabit h; fill(h, {4'000, 4'000, 4'000, 4'000, 60'000});
        expectU(h.medianMs(), 4'000, "clamp big median: median 4000");
        expectU(h.reservedMs(), kMaxReserve, "clamp big median: capped at 3000");
    }
}

// ---------------------------------------------------------------- 2 倍中位数保护
void test_median_guard() {
    {   // 5 条里 4 条 100ms + 1 条 60000ms: p90 被异常值顶飞, 必须回落 median
        kin::LaunchHabit h; fill(h, {100, 100, 100, 100, 60'000});
        expectB(h.valid(), true, "guard: valid");
        expectU(h.medianMs(), 100, "guard: median 100");
        expectU(h.p90Ms(), 60'000, "guard: p90 is the outlier");
        expectU(h.reservedMs(), 100, "guard: falls back to median");
    }
    {   // 4 条: 同理
        kin::LaunchHabit h; fill(h, {200, 200, 200, 60'000});
        expectU(h.reservedMs(), 200, "guard n=4: median fallback");
    }
    {   // 7 条(保护仍生效) vs 8 条(保护关闭) 成对对比, 钉住 count()<8 的边界
        kin::LaunchHabit seven;
        fill(seven, {100, 100, 100, 100, 100, 100, 60'000});
        expectI(seven.count(), 7, "guard: 7 samples");
        expectU(seven.reservedMs(), 100, "guard applies at 7 samples");

        kin::LaunchHabit eight;
        fill(eight, {100, 100, 100, 100, 100, 100, 100, 60'000});
        expectI(eight.count(), 8, "guard: 8 samples");
        expectU(eight.p90Ms(), 60'000, "guard: p90 still the outlier at 8");
        expectU(eight.reservedMs(), kMaxReserve, "guard disabled at 8 samples");
    }
    {   // p90 没超过 2*median 时不能误触发
        kin::LaunchHabit h; fill(h, {100, 200, 300, 400});
        expectU(h.medianMs(), 250, "guard no-trip: median 250");
        expectU(h.reservedMs(), 400, "guard no-trip: keeps p90 400");
    }
    {   // 恰好等于 2*median 也不触发(条件是严格大于)
        kin::LaunchHabit h; fill(h, {100, 100, 100, 200});
        expectU(h.medianMs(), 100, "guard strict: median 100");
        expectU(h.reservedMs(), 200, "guard strict: p90 == 2*median is kept");
    }
    {   // 保护必须用未 clamp 的 p90: 5000 > 2*1800, 应回落 1800,
        // 而不是先 clamp 到 3000 后因为 3000 < 3600 而漏判、把预留顶在上限。
        kin::LaunchHabit h; fill(h, {1'800, 1'800, 1'800, 5'000});
        expectU(h.medianMs(), 1'800, "guard order: median 1800");
        expectU(h.p90Ms(), 5'000, "guard order: raw p90 5000");
        expectU(h.reservedMs(), 1'800, "guard order: raw p90 trips guard -> 1800");
    }
    {   // 异常值在中间而不是末尾, 结论一样(排序与索引都要对)
        kin::LaunchHabit h; fill(h, {150, 60'000, 150, 150, 150});
        expectU(h.medianMs(), 150, "guard mid-outlier: median");
        expectU(h.reservedMs(), 150, "guard mid-outlier: median fallback");
    }
}

// ---------------------------------------------------------------- 极端输入
void test_extremes() {
    {   // 全部相同 -> median/p90/reserved 三者相等, 且没有 clamp 副作用
        kin::LaunchHabit h;
        for (int i = 0; i < 10; ++i) h.add(150, 1000 + i);
        expectU(h.medianMs(), 150, "same: median");
        expectU(h.p90Ms(), 150, "same: p90");
        expectU(h.reservedMs(), 150, "same: reserved");
    }
    {   // 全部相同且取最小合法值
        kin::LaunchHabit h;
        for (int i = 0; i < 24; ++i) h.add(1, 1000 + i);
        expectU(h.medianMs(), 1, "same min: median");
        expectU(h.p90Ms(), 1, "same min: p90");
        expectU(h.reservedMs(), 1, "same min: reserved");
    }
    {   // 环满且全部最大合法值
        kin::LaunchHabit h;
        for (int i = 0; i < 24; ++i) h.add(60'000, 1000 + i);
        expectI(h.count(), 24, "same max: count 24");
        expectU(h.medianMs(), 60'000, "same max: median");
        expectU(h.p90Ms(), 60'000, "same max: p90");
        expectU(h.reservedMs(), kMaxReserve, "same max: reserved capped");
    }
    {   // 单调递增到上限: 预留不该超过最后一条
        kin::LaunchHabit h;
        for (unsigned i = 1; i <= 6; ++i) h.add(i * 400u, 1000 + static_cast<long>(i));
        expectU(h.p90Ms(), 2'400, "ramp: p90");
        expectU(h.reservedMs(), 2'400, "ramp: reserved under cap");
    }
}

// ---------------------------------------------------------------- 不变量(伪随机压测)
void test_invariants() {
    unsigned state = 0x1234'5678u;
    auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    const long base = 5'000'000L;
    bool ok = true;
    for (int round = 0; round < 200 && ok; ++round) {
        kin::LaunchHabit h;
        const int n = static_cast<int>(next() % 31u);        // 0..30, 含超过环容量的情况
        for (int i = 0; i < n; ++i) {
            const unsigned ms = next() % 60'002u;            // 含 0 与 >60000 的非法样本
            const long ts = base + static_cast<long>(next() % 61u) * 43'200L - 20L * 86'400L;
            h.add(ms, ts);
        }
        const long now = base + static_cast<long>(next() % 41u) * 86'400L - 15L * 86'400L;
        h.prune(now);

        const int c = h.count();
        const unsigned med = h.medianMs();
        const unsigned p90 = h.p90Ms();
        const unsigned res = h.reservedMs();

        if (c < 0 || c > kin::LaunchHabit::kMaxSamples) ok = false;
        if (h.valid() != (c >= kin::LaunchHabit::kMinSamples)) ok = false;
        if (c == 0 && (med != 0 || p90 != 0 || res != 0)) ok = false;
        if (!h.valid() && res != 0) ok = false;
        if (med > p90) ok = false;                            // 分位数序号单调
        if (res > p90) ok = false;                            // 预留不超过 p90(取中位数时也成立)
        if (res > kin::LaunchHabit::kMaxReserveMs) ok = false; // 永不越上限
        if (p90 > 60'000) ok = false;                         // 只可能来自合法样本
    }
    expectB(ok, true, "invariants hold across 200 randomized rounds");
}

}  // namespace

int main() {
    test_empty_and_clear();
    test_insufficient_and_valid_threshold();
    test_median_parity();
    test_p90_index_boundaries();
    test_invalid_ms_ignored();
    test_ring_overwrite();
    test_prune();
    test_reserved_clamp();
    test_median_guard();
    test_extremes();
    test_invariants();

    if (g_failed != 0) {
        std::printf("FAIL launch habit: %d of %d assertions failed\n", g_failed, g_checks);
        return 1;
    }
    std::printf("PASS launch habit: %d assertions in 11 cases\n", g_checks);
    return 0;
}
