// 自带 JSON 解析器的健壮性回归测试。
// 背景(通篇检测 #1): 对象/数组值分支的 default 只在当前字符是数字时推进游标;
// 遇到 `performance`(漏引号)、数组里的 `}`、字母等, 既不推进 begin 也不置 result,
// 外层 while(begin<end && !result) 永久空转 —— 一份写坏的 config.json 就能把守护挂死。
//
// 每个用例用 alarm(3) 兜底: 解析器若死循环, 进程会退出码 128+SIGALRM, ctest 视为失败。
#include "scheduler.hpp"
#include <unistd.h>
using namespace qlib;
#include <csignal>
#include <cstdio>
#include <cstring>

static int g_fail = 0;

static void expectRc(const char* name, const char* text) {
    json_view_t doc;
    const int rc = json::parse(&doc, text, text + std::strlen(text));
    if (rc != 0) return;  // 非零即正确行为(报错), 具体错误码不做强约束
    std::printf("FAIL %s: parse 应返回错误但得到 0\n", name);
    ++g_fail;
}

static void expectOk(const char* name, const char* text) {
    json_view_t doc;
    const int rc = json::parse(&doc, text, text + std::strlen(text));
    if (rc == 0) return;
    std::printf("FAIL %s: 合法输入不应报错 rc=%d\n", name, rc);
    ++g_fail;
}

int main() {
    // 这些用例若未修复会死循环, alarm 会杀死进程。
    alarm(3);
    expectRc("unquoted bare word", R"({"a":performance})");
    expectRc("array ends with object brace", R"({"models":[0})");
    expectRc("bare letters in array", R"([abc])");
    expectRc("object value is close brace", R"({"a":})");
    expectRc("value is comma", R"({"a":,})");
    expectRc("array leading close", R"(})");
    alarm(0);

    // 合法输入必须仍然可用(不能为了"防死循环"把正常配置也拒了)。
    alarm(3);
    expectOk("empty object", "{}");
    expectOk("normal config fragment", R"({"governor":"schedutil","models":[{"name":"balance"}],"n":1,"b":true})");
    expectOk("numbers", R"([-1,0,3.5])");
    alarm(0);

    if (g_fail) std::printf("FAILED: %d case(s)\n", g_fail);
    else std::printf("OK json malformed: no hang, valid input still parses\n");
    return g_fail ? 1 : 0;
}
