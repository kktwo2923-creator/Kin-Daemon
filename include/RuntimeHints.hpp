// 跨组件的运行时提示(无锁原子)。
//
// 为什么要一个公共头: 息屏功耗优化要求"采样/推流/轮询"随屏幕状态收缩, 但写状态的一方
// (scheduler 的 FSM 线程)和读的一方(MetricsServer 的 publisher 线程、Function 的 GPU 守护)
// 分属不同类, 互相 include 会绕成一圈。这里只放几个 int 原子, 谁写谁读一目了然。
#pragma once
#include <atomic>

namespace kin {

// 监控推流间隔(ms); 0 = 暂停(客户端连上/亮屏时由 scheduler 重新置正数)。
inline std::atomic<int> gPublishIntervalMs{1000};

// MetricsServer 的 cfgFd; start() 填入, stop() 置 -1。写间隔的一方敲一下这个 fd,
// 正在 poll 的发布线程立刻醒来重算(否则"暂停→恢复"要等下一轮超时)。
inline std::atomic<int> gPublishWakeFd{-1};

// 屏幕是否熄灭(1=息屏)。供 GPU 守护把 1s 回读降到 10s。
inline std::atomic<int> gScreenOff{0};

// 息屏且"静默"(没有音频播放、没有明显网络流量)。目前只用于诊断/日志,
// 推流是否暂停由 gPublishIntervalMs 直接表达。
inline std::atomic<int> gScreenOffSilent{0};

// 当前已连接的监控客户端数(MetricsServer accept+1 / 断开-1)。
// 息屏静默暂停时若仍有客户端连着, 只降到 5s 一帧而不是完全停摆(通篇检测 #8:
// 否则 App 挂着悬浮窗但永远收不到息屏期间的数据)。
inline std::atomic<int> gMetricsClients{0};

// 新客户端连上时置 1: publisher 即使处于"暂停"档也要先补一帧, 让 App 立刻有数据。
// 消费方读完清零。
inline std::atomic<int> gPublishKick{0};

// FSM 当前 tick(ms), 由 scheduler 写; 供 `/proc` 级诊断读出"现在多慢"。
inline std::atomic<int> gFsmTickMs{2000};

// 上一次唤醒的耗时(µs)与来源, 仅供 power_diag 日志。0 表示未开启诊断。
inline std::atomic<int> gDiagEnabled{0};

}  // namespace kin
