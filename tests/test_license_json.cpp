// 授权信号解析的回归测试。
// 背景: lic::jsonStr 旧实现把「键名后是 ',' 或 '}'」也当作命中, 随后 j.find(':', k)
// 会跳到后面别的键上, 把别人的值当成本键的值。auth.json 里只要出现一段文本恰好等于
// "paid"(例如 note 字段), 未付费用户就能被判成已付费 —— 这是权限提升, 不只是解析错误。
#include "License.hpp"

#include <cstdio>
#include <string>

static int g_fail = 0;

static void expectStr(const char* what, const std::string& got, const std::string& want) {
    if (got == want) return;
    std::printf("FAIL %s: got '%s' want '%s'\n", what, got.c_str(), want.c_str());
    ++g_fail;
}

int main() {
    // 基本读取
    expectStr("paid bool", lic::jsonStr(R"({"paid":true})", "paid"), "true");
    expectStr("string value", lic::jsonStr(R"({"plan":"forever"})", "plan"), "forever");
    expectStr("spaces", lic::jsonStr("{\n  \"paid\" :  false \n}", "paid"), "false");
    expectStr("null", lic::jsonStr(R"({"paid":null})", "paid"), "");
    expectStr("missing", lic::jsonStr(R"({"plan":"x"})", "paid"), "");

    // 前缀不同的键不能误匹配
    expectStr("paid_at is not paid", lic::jsonStr(R"({"paid_at":123})", "paid"), "");

    // 回归: 值里出现同名字符串时, 不能拿后面别的键的值冒充
    expectStr("decoy in string value",
              lic::jsonStr(R"({"note":"paid","flag":true,"paid":false})", "paid"), "false");
    expectStr("decoy after object",
              lic::jsonStr(R"({"tag":"paid"},"plan":"forever","paid":true})", "plan"), "forever");

    // 付费判定的端到端语义(与 readAuth 一致: "true"/"1" 才算已付费)
    {
        const std::string j = R"({"note":"paid","flag":true,"paid":false})";
        const std::string paid = lic::jsonStr(j, "paid");
        const bool isPaid = (paid == "true" || paid == "1");
        if (isPaid) { std::printf("FAIL decoy must not grant paid\n"); ++g_fail; }
    }
    {
        const std::string j = R"({"paid":true,"plan":"forever"})";
        const std::string paid = lic::jsonStr(j, "paid");
        if (!(paid == "true" || paid == "1")) { std::printf("FAIL real paid must pass\n"); ++g_fail; }
    }

    if (g_fail == 0) std::printf("test_license_json: all passed\n");
    return g_fail == 0 ? 0 : 1;
}
