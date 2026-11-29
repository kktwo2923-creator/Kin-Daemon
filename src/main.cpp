#include "scheduler.hpp"
#include "License.hpp"
#include "Logger.hpp"
#include "MetricsServer.hpp"
#include <csignal>
#include <atomic>
#include <cstdio>
#include <thread>
#include <chrono>
#include <cerrno>
#include <unistd.h>
#include <sys/eventfd.h>
#include <poll.h>

static std::atomic<bool> g_run{true};
// 复查线程的可中断等待句柄: 收到停机信号时唤醒它立即退出(避免每秒空轮询)。
static int g_wakefd = -1;
static void onSignal(int) {
    g_run.store(false, std::memory_order_relaxed);
    // 信号处理里只做异步信号安全操作: eventfd_write 仅是一次 write(2) 系统调用。
    if (g_wakefd >= 0) { (void)eventfd_write(g_wakefd, 1); }
}

int main(void) {
    signal(SIGTERM, onSignal);
    signal(SIGINT,  onSignal);
    // 指标推流向已断开的 App 客户端 write 会触发 SIGPIPE, 默认会杀掉进程; 忽略之, 让 write 返回 EPIPE。
    signal(SIGPIPE, SIG_IGN);

    Logger licLog;

    // ===== 授权状态(App 驱动: 只读 App 下发的付费信号, 不阻断运行) =====
    // 守护无条件运行; 是否付费由 App 写入 auth.json 告知(App 是付费权威, 功能级付费墙在 App 端)。
    {
        lic::Result r = lic::readAuth();
        licLog.Info("授权状态: %s (%s)", r.paid ? "已付费" : "未付费", r.reason.c_str());
    }

    // 停机/唤醒用的 eventfd(signal handler 只做一次 write)。
    g_wakefd = eventfd(0, EFD_CLOEXEC);

    // ===== Scene 式指标推流(native daemon + 本地 Socket) =====
    // 守护常驻、已是 root、本就在读这些 sysfs, 由它统一采集再经抽象 unix socket 推给 App,
    // 取代 App 每秒 fork 多次 root shell 的高开销取数。App 侧可降级(读不到 socket 就走原路)。
    MetricsServer metrics(g_run);
    metrics.start();

    // 仅做调度。频率/GPU/电量等遥测与存活判定交给前端 App 自行读取 sysfs / pidof，
    // 守护进程不再写 status.json / daemon.alive。
    Schedule sched;

    while (g_run.load(std::memory_order_relaxed)) {
        if (g_wakefd >= 0) {
            struct pollfd pfd { g_wakefd, POLLIN, 0 };
            int pr = poll(&pfd, 1, -1);
            if (pr < 0 && errno == EINTR) continue;
        } else {
            sleep(1);
        }
    }

    metrics.stop();
    if (g_wakefd >= 0) { close(g_wakefd); g_wakefd = -1; }
    return 0;
}
