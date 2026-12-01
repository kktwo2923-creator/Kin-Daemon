// ModelMeta / HashBuilder 单元测试
// 覆盖: FNV-1a 标准向量、分隔符防碰撞、onLoad 四分支、onConfigApplied、
//       持久化结果、样本饱和、toLine/parseLine 往返与畸形输入拒绝。
#include "ModelMeta.hpp"

#include <cstdio>
#include <cstring>
#include <string>

using kin::HashBuilder;
using kin::ModelMeta;
using kin::ModelOrigin;

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; auto _a = (a); auto _b = (b); if (!(_a == _b)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); } } while (0)

static void testFnvVectors() {
    CHECK_EQ(HashBuilder::fnv1a(""), 0xcbf29ce484222325ULL);
    CHECK_EQ(HashBuilder::fnv1a("a"), 0xaf63dc4c8601ec8cULL);
    CHECK_EQ(HashBuilder::fnv1a("foobar"), 0x85944171f73967e8ULL);

    HashBuilder b;
    CHECK_EQ(b.value(), HashBuilder::kOffsetBasis);
    b.addByte('a');
    CHECK_EQ(b.value(), 0xaf63dc4c8601ec8cULL);
    b.reset();
    CHECK_EQ(b.value(), HashBuilder::kOffsetBasis);
}

static void testSeparator() {
    HashBuilder a, b;
    a.addStr("ab"); a.addStr("c");
    b.addStr("a");  b.addStr("bc");
    CHECK(a.value() != b.value());

    HashBuilder e1, e2;
    e1.addStr(""); e1.addStr("ab");
    e2.addStr("ab");
    CHECK(e1.value() != e2.value());

    HashBuilder n1, n2;
    n1.addStr(nullptr);
    n2.addStr("");
    CHECK_EQ(n1.value(), n2.value());
}

static void testLoadBranches() {
    const unsigned long long H = 0x1122334455667788ULL;

    {   // 无文件 → new, generation=1
        ModelMeta m;
        m.onLoad(false, false, 0, 0, 0, H);
        CHECK(m.origin == ModelOrigin::New);
        CHECK_EQ(m.generation, 1u);
        CHECK_EQ(m.configHash, H);
        CHECK_EQ(m.sampleCount, 0u);
        CHECK(std::strcmp(kin::modelOriginToken(m.origin), "new") == 0);
    }
    {   // 有效且同指纹 → continued
        ModelMeta m;
        m.onLoad(true, true, 7, H, 42, H);
        CHECK(m.origin == ModelOrigin::Continued);
        CHECK_EQ(m.generation, 7u);
        CHECK_EQ(m.sampleCount, 42u);
    }
    {   // 有效但指纹不同 → config_reset，代数+1，样本清零
        ModelMeta m;
        m.onLoad(true, true, 7, 0xDEADBEEFULL, 42, H);
        CHECK(m.origin == ModelOrigin::ConfigReset);
        CHECK_EQ(m.generation, 8u);
        CHECK_EQ(m.configHash, H);
        CHECK_EQ(m.sampleCount, 0u);
    }
    {   // 文件损坏 → integrity_reset
        ModelMeta m;
        m.onLoad(true, false, 3, 0, 99, H);
        CHECK(m.origin == ModelOrigin::IntegrityReset);
        CHECK_EQ(m.generation, 4u);
        CHECK_EQ(m.sampleCount, 0u);
    }
    {   // diskGeneration=0 的退化情形
        ModelMeta m;
        m.onLoad(true, true, 0, H, 5, H);
        CHECK_EQ(m.generation, 1u);
        ModelMeta m2;
        m2.onLoad(true, false, 0, 0, 0, H);
        CHECK_EQ(m2.generation, 1u);
    }
}

static void testConfigApplied() {
    const unsigned long long H1 = 0x1111ULL, H2 = 0x2222ULL;
    ModelMeta m;
    m.onLoad(false, false, 0, 0, 0, H1);
    CHECK_EQ(m.generation, 1u);

    CHECK(!m.onConfigApplied(H1));          // 指纹未变
    CHECK_EQ(m.generation, 1u);

    CHECK(m.onConfigApplied(H2));           // 指纹变化
    CHECK_EQ(m.generation, 2u);
    CHECK(m.origin == ModelOrigin::ConfigReset);
    CHECK_EQ(m.configHash, H2);
    CHECK_EQ(m.sampleCount, 0u);

    CHECK(!m.onConfigApplied(H2));          // 再次同值不换代
    CHECK_EQ(m.generation, 2u);
}

static void testPersistAndSamples() {
    ModelMeta m;
    m.onPersistResult(false, 28);
    CHECK(!m.persistOk);
    CHECK_EQ(m.persistErrno, 28);
    m.onPersistResult(true, 0);
    CHECK(m.persistOk);
    CHECK_EQ(m.persistErrno, 0);

    ModelMeta s;
    s.addSamples(5);
    CHECK_EQ(s.sampleCount, 5u);
    s.addSamples(0);
    CHECK_EQ(s.sampleCount, 5u);
    for (int i = 0; i < 100; ++i) s.addSamples(100000000u);
    CHECK_EQ(s.sampleCount, ModelMeta::kMaxSamples);   // 饱和，不溢出
}

static void testRoundTrip() {
    ModelMeta m;
    m.onLoad(true, true, 12, 0xAABBCCDDEEFF0011ULL, 77, 0xAABBCCDDEEFF0011ULL);
    m.origin = ModelOrigin::ConfigReset;
    const std::string line = m.toLine();
    CHECK(line.rfind("meta=", 0) == 0);
    CHECK(!line.empty() && line.back() == '\n');

    ModelMeta out;
    CHECK(ModelMeta::parseLine(line.c_str(), out));
    CHECK_EQ(out.modelVersion, m.modelVersion);
    CHECK_EQ(out.generation, m.generation);
    CHECK_EQ(out.configHash, m.configHash);
    CHECK_EQ(static_cast<unsigned>(out.origin), static_cast<unsigned>(m.origin));
    CHECK_EQ(out.sampleCount, m.sampleCount);
    CHECK(out.persistOk);                    // parse 不改变持久化状态
}

static void testMalformed() {
    auto rejected = [](const char* s) {
        ModelMeta out;
        out.generation = 4242;               // 确保失败时不被污染
        out.configHash = 0x55AAULL;
        const bool ok = ModelMeta::parseLine(s, out);
        return !ok && out.generation == 4242 && out.configHash == 0x55AAULL;
    };
    CHECK(rejected(""));
    CHECK(rejected("\n"));
    CHECK(rejected("meta=\n"));
    CHECK(rejected("meta=1,2,3,4\n"));                 // 字段不足
    CHECK(rejected("meta=1,2,3,4,5,6\n"));             // 字段过多
    CHECK(rejected("meta=0,1,3,4,5\n"));               // version 越界
    CHECK(rejected("meta=1025,1,3,4,5\n"));
    CHECK(rejected("meta=1,-2,3,4,5\n"));              // 负数
    CHECK(rejected("meta=1,2,abc,4,5\n"));             // 非法 hash
    CHECK(rejected("meta=1,2,3,9,5\n"));               // origin 越界
    CHECK(rejected("meta=1,100000001,3,4,5\n"));       // generation 越界
    CHECK(rejected("meta=1,2,3,4,100000001\n"));       // sample 越界
    CHECK(rejected("notmeta=1,2,3,4,5\n"));

    {   // 容忍首尾空白
        ModelMeta out;
        CHECK(ModelMeta::parseLine("  meta=1,2,3,4,5  \n", out));
        CHECK_EQ(out.generation, 2u);
    }
    {   // 0 代/0 样本是合法值
        ModelMeta out;
        CHECK(ModelMeta::parseLine("meta=1,0,0,0,0\n", out));
    }
}

int main() {
    testFnvVectors();
    testSeparator();
    testLoadBranches();
    testConfigApplied();
    testPersistAndSamples();
    testRoundTrip();
    testMalformed();

    if (g_fail != 0) {
        std::printf("FAIL model meta: %d/%d assertions failed\n", g_fail, g_checks);
        return 1;
    }
    std::printf("PASS model meta: %d assertions\n", g_checks);
    return 0;
}
