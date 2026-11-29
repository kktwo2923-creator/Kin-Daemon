#include "PerfLimitRestore.hpp"
#include <cstdio>
#include <cstring>

// 用临时目录模拟 sysfs，验证检测与恢复逻辑。
// 测试策略：把 replaceBinaries/clearForgedThermal 的核心判定抽成纯函数即可测；
// 这里直接测"IsEmptyFile / dirEmptyOrMissing"这两个判定与 State 语义，
// 真实的写操作只能真机验证（sysfs 不在这里）。

int main() {
    using namespace kin::perfguard;

    char dir[] = "/tmp/kin_perfguard_XXXXXX";
    if (!mkdtemp(dir)) { std::puts("SKIP: mkdtemp failed"); return 0; }

    char empty[256], full[256], sub[256];
    std::snprintf(empty, sizeof(empty), "%s/empty.bin", dir);
    std::snprintf(full,  sizeof(full),  "%s/full.bin",  dir);
    std::snprintf(sub,   sizeof(sub),   "%s/config",    dir);

    // 1) isEmptyFile: 0 字节 = 被替空
    FILE* f = std::fopen(empty, "w");
    std::fclose(f);
    if (!isEmptyFile(empty)) { std::puts("FAIL: 0 字节应判定为被替空"); return 1; }

    // 2) 有内容 = 未被替空
    f = std::fopen(full, "w");
    std::fputs("elf-binary", f);
    std::fclose(f);
    if (isEmptyFile(full)) { std::puts("FAIL: 非空文件不应判定为被替空"); return 2; }

    // 3) 不存在的路径 = 不是"被替空"（缺失≠替空，不能误报）
    char missing[256];
    std::snprintf(missing, sizeof(missing), "%s/nope.bin", dir);
    if (isEmptyFile(missing)) { std::puts("FAIL: 缺失文件不应判为被替空"); return 3; }

    // 4) dirEmptyOrMissing: 不存在 → true
    if (!dirEmptyOrMissing("/nonexistent_dir_xyz")) { std::puts("FAIL: 缺失目录应视为空"); return 4; }

    // 5) dirEmptyOrMissing: 空目录 → true
    ::mkdir(sub, 0755);
    if (!dirEmptyOrMissing(sub)) { std::puts("FAIL: 空目录应为空"); return 5; }

    // 6) dirEmptyOrMissing: 有文件 → false
    char inside[256];
    std::snprintf(inside, sizeof(inside), "%s/inside.txt", sub);
    f = std::fopen(inside, "w");
    std::fputs("x", f);
    std::fclose(f);
    if (dirEmptyOrMissing(sub)) { std::puts("FAIL: 非空目录不应判空"); return 6; }

    // 7) State::clean 语义
    State s;
    if (!s.clean()) { std::puts("FAIL: 全新 State 应为 clean"); return 7; }
    s.replacedCount = 1;
    if (s.clean()) { std::puts("FAIL: 有替空项不应 clean"); return 8; }

    // 清理
    ::unlink(inside); ::unlink(empty); ::unlink(full); ::rmdir(sub); ::rmdir(dir);
    std::puts("PASS perf guard: 0字节判定/目录空判定/State 语义");
    return 0;
}
