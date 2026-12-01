// 应用启动/切换的预留时长学习器(LaunchHabit) —— 给现有 LaunchBoost 用。
//
// 背景: Kin 的 LaunchBoost 目前是一个写死的提升窗口 —— 不管这台机器上、这个 App 到底几百毫秒
// 还是好几秒才真正热起来, 都给同样长的满频时段。留短了, 用户眼前还是白屏、首帧慢慢画;
// 留长了, 就是白白烧掉几百毫秒的功耗预算(LaunchBoost 是突发大核 + 高 GPU 档, 单位时间耗电很高)。
//
// 思路: 每观察到一次"启动/切换实际耗时", 就丢进这个定长环; 只有样本足够(kMinSamples)且数据
// 可信(p90 没被单次异常启动顶飞)时才吐出预留毫秒数, 否则返回 0 —— 调用方看到 0 就沿用固定值。
// 也就是"学不出来就不乱猜": 冷启动、系统卡顿、输入法抢前台这些噪声宁可不要, 也不要让预留
// 长期顶在上限上白白耗电。
//
// 三条实现约束, 与 Kin 其它 header 保持一致:
//   · 纯头文件 + 只用标准库; Linux 主机与 Android NDK 都能直接编译;
//   · 无异常、无 RTTI、无动态分配 —— 内部只有 kMaxSamples 长的固定数组, 全部走栈;
//   · 每次调用最坏 O(kMaxSamples^2)(24 个元素的插入排序), 切应用时调一次, 无关紧要。
#pragma once

namespace kin {

struct LaunchHabit {
    // ---- 契约常量 ----
    static constexpr int      kMaxSamples  = 24;             // 环容量: 够算 p90, 又不至于把很久以前的
                                                             // 机型状态带进来(约等于最近二十几次启动)
    static constexpr int      kMinSamples  = 4;              // 少于 4 条时任何分位数都没有意义
    static constexpr unsigned kMaxReserveMs = 3000;          // 预留上限: 再长的满频时段收益已经为负
    static constexpr long     kMaxAgeSec   = 30L * 86400L;   // 样本保鲜期 30 天: 跨版本/跨季节的
                                                             // 系统状态变化后, 老样本不再代表现在

    static_assert(kMinSamples > 0 && kMinSamples <= kMaxSamples, "kMinSamples must fit in the ring");
    static_assert(kMaxReserveMs > 0, "reserve ceiling must be positive");

    // ---- 采样 ----

    // 记录一次启动耗时。ms==0(没测到)或 ms>60000(一分钟以上还没起来, 基本是用户切走了/机器卡死)
    // 视为无效样本直接忽略 —— 让它进环只会污染中位数和 p90。
    // 环满之后覆盖 ts 最旧的那条; 时间戳单调递增时, 这等价于"覆盖最早插入的那条"。
    void add(unsigned ms, long nowSec) noexcept {
        if (ms == 0u || ms > kMaxInputMs) return;
        if (n_ < kMaxSamples) {
            s_[n_].ms = ms;
            s_[n_].ts = nowSec;
            ++n_;
            return;
        }
        // 找出 ts 最小的槽位。平票取下标最小的那个(稳定的确定行为, 不依赖插入顺序)。
        int oldest = 0;
        for (int i = 1; i < n_; ++i) {
            if (s_[i].ts < s_[oldest].ts) oldest = i;
        }
        s_[oldest].ms = ms;
        s_[oldest].ts = nowSec;
    }

    // 丢弃过期与"来自未来"的样本。
    //   · nowSec - ts > kMaxAgeSec → 过期, 删;
    //   · nowSec < ts               → 时间戳在将来, 说明时钟被改过/数据是脏的, 删(否则它会永远
    //                                 不过期, 而且会让 age 计算变成负数把整个环算乱)。
    // 保留的样本按原有相对顺序压紧, 不做额外排序。
    void prune(long nowSec) noexcept {
        int w = 0;
        for (int i = 0; i < n_; ++i) {
            const long ts = s_[i].ts;
            if (nowSec < ts) continue;                 // 未来时间戳: 无效
            if (nowSec - ts > kMaxAgeSec) continue;    // 过期
            if (w != i) s_[w] = s_[i];
            ++w;
        }
        n_ = w;
    }

    int  count() const noexcept { return n_; }
    void clear() noexcept { n_ = 0; }

    // 样本够不够下结论。不够时 reservedMs() 一律返回 0, 调用方沿用固定值。
    bool valid() const noexcept { return n_ >= kMinSamples; }

    // ---- 统计量(均为升序样本上的取值, 不改动内部数据) ----

    // 无样本返回 0; 奇数个取正中, 偶数个取中间两个的平均(向下取整)。
    unsigned medianMs() const noexcept {
        if (n_ == 0) return 0u;
        unsigned v[kMaxSamples];
        const int n = sortedCopy(v);
        if ((n & 1) != 0) return v[n / 2];
        // 用 unsigned long 求和: 单条最大 60000, unsigned 也不会溢出, 但显式升位更稳妥。
        return static_cast<unsigned>((static_cast<unsigned long>(v[n / 2 - 1]) + v[n / 2]) / 2UL);
    }

    // 无样本返回 0。升序后取索引 ceil(0.9*n)-1:
    //   n=1→0  n=2→1  n=3→2  n=4→3  n=5→4  n=10→8  n=24→21
    // 用整数算式 (9n+9)/10-1 表达 ceil(0.9n)-1, 避免浮点(本进程不做浮点运算)。
    // 选 p90 而不是 max: 单次异常启动不该决定常态预留; 它同样比平均值稳, 不会被快样本稀释。
    unsigned p90Ms() const noexcept {
        if (n_ == 0) return 0u;
        unsigned v[kMaxSamples];
        const int n = sortedCopy(v);
        int idx = (9 * n + 9) / 10 - 1;
        if (idx < 0) idx = 0;
        if (idx > n - 1) idx = n - 1;
        return v[idx];
    }

    // 给 LaunchBoost 的预留毫秒数。!valid() → 0(没学会就别猜)。
    // 否则: 取 p90 → clamp 到 [0, kMaxReserveMs] → 若 count()<8 且 p90 > 2*median 则改用 median
    // (样本少的时候一条异常值就能把 p90 变成 max, 从而把预留顶到上限, 白白耗电) → 再 clamp。
    // 注: 参与 2*median 比较的是已 clamp 过的 p90, 即按"取 p90 → clamp → 判别 → 再 clamp"的顺序,
    //     与方法注释里的步骤一一对应。
    unsigned reservedMs() const noexcept {
        if (!valid()) return 0u;
        // 保护判据用【未 clamp 的 p90】: 单次异常启动(如 5000ms)本身就会被 clamp 到 3000 上限,
        // 若先 clamp 再比较, "异常值把预留顶到上限" 这种情况反而漏判 —— 正是这条保护要挡的场景。
        const unsigned raw = p90Ms();
        unsigned r = clampReserve(raw);
        if (n_ < kGuardSamples) {
            const unsigned m = medianMs();
            if (raw > 2u * m) r = m;   // 2u*m: m<=60000, 不会溢出
        }
        return clampReserve(r);
    }

private:
    // add() 的输入上限: 超过它的样本视为"没热起来", 不入环。
    static constexpr unsigned kMaxInputMs   = 60000u;
    // 低于这个样本数时启用 2 倍中位数保护(样本少 → p90 本身就是个不可靠统计量)。
    static constexpr int      kGuardSamples = 8;

    struct Sample {
        unsigned ms = 0;
        long     ts = 0;
    };

    static unsigned clampReserve(unsigned v) noexcept {
        return v > kMaxReserveMs ? kMaxReserveMs : v;
    }

    // 把 n_ 条样本的 ms 升序拷进 out, 返回条数。插入排序: n<=24 且数据基本有序, 比
    // std::sort 的模板展开更省代码体积(Kin 的 Release 用 -Os)。
    int sortedCopy(unsigned (&out)[kMaxSamples]) const noexcept {
        for (int i = 0; i < n_; ++i) out[i] = s_[i].ms;
        for (int i = 1; i < n_; ++i) {
            const unsigned key = out[i];
            int j = i - 1;
            while (j >= 0 && out[j] > key) {
                out[j + 1] = out[j];
                --j;
            }
            out[j + 1] = key;
        }
        return n_;
    }

    Sample s_[kMaxSamples]{};
    int    n_ = 0;
};

} // namespace kin
