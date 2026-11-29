// mode.txt 解析回归(host): 验证 BOM / 两端空白 / 大小写归一化。
// 用法: modecheck   —— 需要 /sdcard/Android/Kin 可写。
#include "JsonConfig.hpp"
#include <cstdio>
#include <string>

static void writeRaw(const char* text) {
    FILE* f = fopen("/sdcard/Android/Kin/mode.txt", "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

int main() {
    struct Case { const char* raw; const char* want; const char* name; } cases[] = {
        {"balance\n",                    "balance",     "plain"},
        {"auto\n",                       "auto",        "auto"},
        {"AUTO\n",                       "auto",        "upper"},
        {"  performance  \n",            "performance", "surrounding spaces"},
        {"\xEF\xBB\xBF" "auto\n",         "auto",        "utf8 bom"},
        {"Balanced\r\n",                 "balanced",    "crlf+case"},
        {"",                             "",            "empty (readConfig falls back)"},
    };
    int bad = 0;
    for (auto& c : cases) {
        writeRaw(c.raw);
        JsonConfig conf;
        conf.LoadConfig();
        const bool ok = (conf.mode == c.want);
        std::printf("%-18s raw=%-22s got=%-12s want=%-12s %s\n", c.name, c.raw,
                    conf.mode.c_str(), c.want, ok ? "ok" : "FAIL");
        if (!ok) bad++;
    }
    std::printf("%d/%d passed\n", (int)(sizeof(cases)/sizeof(cases[0])) - bad,
                (int)(sizeof(cases)/sizeof(cases[0])));
    return bad ? 1 : 0;
}
