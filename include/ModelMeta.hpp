// Kin 模型元数据 / 配置指纹(header-only, 无异常、无 RTTI)
//
// 解决的问题: daemon 每次重启都会重新载入模型与配置, 但「这次重启前后是不是同一套配置」
// 只能靠持久化文件自己说明。旧实现没有这条线索, 于是配置一被改写(或持久化文件损坏被截断),
// 上一代攒下的续航样本仍然接着算, 统计被脏数据污染。
//
// 这里把「配置指纹 + 代数 + 起始原因」压成一行 ASCII 落盘:
//
//   meta=<modelVersion>,<generation>,<configHash>,<origin>,<sampleCount>\n
//
//   · configHash  = 配置项的 64 位 FNV-1a 指纹, 由 HashBuilder 逐字段累加(见下"防碰撞")。
//   · generation  = 第几代模型; 只要 configHash 变了就开新一代, 旧样本必须清零。
//   · origin      = 这一代是怎么开的(new / continued / config_reset / integrity_reset),
//                   用于日志与排障: 频繁 config_reset 说明配置在被反复改写。
//   · sampleCount = 本代已累计的续航样本数, 饱和加法封顶 kMaxSamples。
//
// 防碰撞: HashBuilder::addStr 在字符串末尾补一个 0xFF 分隔符, 所以 {"ab","c"} 与 {"a","bc"}
// 的指纹不同 —— 否则字段拼接会退化成一个无边界的大字符串, 换一种切分方式就撞在一起。
// 数字统一按大端 8 字节进哈希, 与主机字节序无关(Linux x86_64 / Android aarch64 结果一致)。
//
// 约束(有意为之): 只依赖 <cstddef>/<cstdint>/<cstring>/<string>; 不抛异常、不用 RTTI、
// 不碰任何 POSIX/Android API, 因此同一份头文件在 Linux 主机单测与 Android NDK 下都能编译。
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace kin {

// 这一代模型的起始原因。数值会落盘, 新增只能往后加, 不要改动既有取值。
enum class ModelOrigin : unsigned char {
    Unknown = 0,
    New = 1,
    Continued = 2,
    ConfigReset = 3,
    IntegrityReset = 4,
};

// origin 的合法上界(落盘校验用)。与 ModelOrigin 最后一个枚举值保持一致。
inline constexpr unsigned char kModelOriginMax = 4;

// 落盘用的稳定短名(日志/诊断可读)。未知取值一律回 "unknown", 不抛错。
inline const char* modelOriginToken(ModelOrigin origin) {
    switch (origin) {
        case ModelOrigin::New:            return "new";
        case ModelOrigin::Continued:      return "continued";
        case ModelOrigin::ConfigReset:    return "config_reset";
        case ModelOrigin::IntegrityReset: return "integrity_reset";
        case ModelOrigin::Unknown:        break;
    }
    return "unknown";
}

// 64 位 FNV-1a 增量哈希。
//
// 标准向量(纯字节、不加分隔符, 可用 fnv1a() 直接核对):
//   ""       -> 0xcbf29ce484222325
//   "a"      -> 0xaf63dc4c8601ec8c
//   "foobar" -> 0x85944171f73967e8
class HashBuilder {
public:
    // FNV-1a 64 参数: offset basis / prime。
    static constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    static constexpr std::uint64_t kPrime = 1099511628211ULL;
    // 字符串字段的分隔符(不在合法 UTF-8/ASCII 配置项里出现, 不会与内容混淆)。
    static constexpr unsigned char kSep = 0xFFu;

    constexpr HashBuilder() = default;

    // 纯 FNV-1a: 对 [data, data+n) 逐字节累加, 不追加任何分隔符。data 可为 nullptr(n==0)。
    static std::uint64_t fnv1aBytes(const void* data, std::size_t n) {
        std::uint64_t h = kOffsetBasis;
        const unsigned char* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < n; ++i) {
            h ^= static_cast<std::uint64_t>(p[i]);
            h *= kPrime;
        }
        return h;
    }

    // 纯 FNV-1a 的字符串重载(不含分隔符), 用于对齐上面的标准测试向量。
    // nullptr 视为空串。
    static std::uint64_t fnv1a(const char* s) {
        return fnv1aBytes(s, (s == nullptr) ? 0 : std::strlen(s));
    }

    // 回到初始状态(可复用同一个 builder)。
    void reset() { h_ = kOffsetBasis; }

    // 当前指纹。
    std::uint64_t value() const { return h_; }

    // 单个字节。
    void addByte(unsigned char b) {
        h_ ^= static_cast<std::uint64_t>(b);
        h_ *= kPrime;
    }

    // 无符号 64 位 → 大端 8 字节(与主机字节序无关)。
    void addU64(std::uint64_t v) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            addByte(static_cast<unsigned char>((v >> shift) & 0xFFULL));
        }
    }

    // 有符号 64 位 → 按补码重解释为无符号(负数与同值无符号数编码一致)。
    void addI64(std::int64_t v) { addU64(static_cast<std::uint64_t>(v)); }

    // 布尔 → 单字节 0x00 / 0x01。
    void addBool(bool v) { addByte(v ? 1u : 0u); }

    // 字符串 → 逐字节, 然后【一定】追加 0xFF 分隔符(空串也追加, 所以 {"", "ab"} ≠ {"ab"})。
    // nullptr 视为空串。
    void addStr(const char* s) {
        if (s != nullptr) {
            for (const char* p = s; *p != '\0'; ++p) {
                addByte(static_cast<unsigned char>(*p));
            }
        }
        addByte(kSep);
    }

private:
    std::uint64_t h_ = kOffsetBasis;
};

// 模型元数据: 落盘一行, 重启后据以判断「延续 / 配置改写 / 文件损坏」。
struct ModelMeta {
    // 落盘校验边界。generation 与 sampleCount 共用 1e8 这个上限(远超实际值域)。
    static constexpr unsigned kMinVersion = 1;
    static constexpr unsigned kMaxVersion = 1024;
    static constexpr unsigned kMaxGeneration = 100000000u;
    static constexpr unsigned kMaxSamples = 100000000u;

    ModelOrigin origin = ModelOrigin::Unknown;
    unsigned modelVersion = 1;
    unsigned generation = 0;
    unsigned long long configHash = 0;
    bool persistOk = true;
    int persistErrno = 0;
    unsigned sampleCount = 0;

    // 启动时根据「磁盘上有什么」+「当前配置指纹」决定这一代模型的起点。
    //
    //   filePresent == false            → New:            第一代(gen=1), 无样本。
    //   filePresent && !fileValid       → IntegrityReset: 文件在但坏了, 保守地开新一代。
    //   valid && diskHash == currentHash→ Continued:      同一套配置, 继承代数与样本。
    //   valid && diskHash != currentHash→ ConfigReset:    配置被改写, 开新一代并清样本。
    //
    // diskGeneration == 0 视为「磁盘上还没有代数」(空文件/首次), 归一成 1, 避免写出 gen=0。
    // persistOk / persistErrno 描述的是写盘结果, 与本函数无关, 保持调用前的值。
    void onLoad(bool filePresent, bool fileValid, unsigned diskGeneration,
                unsigned long long diskHash, unsigned diskSamples,
                unsigned long long currentHash) {
        if (!filePresent) {
            origin = ModelOrigin::New;
            generation = 1;
            configHash = currentHash;
            sampleCount = 0;
            return;
        }
        if (!fileValid) {
            origin = ModelOrigin::IntegrityReset;
            generation = (diskGeneration == 0) ? 1u : (diskGeneration + 1u);
            configHash = currentHash;
            sampleCount = 0;
            return;
        }
        if (diskHash == currentHash) {
            origin = ModelOrigin::Continued;
            generation = (diskGeneration == 0) ? 1u : diskGeneration;
            configHash = currentHash;
            sampleCount = diskSamples;
            return;
        }
        origin = ModelOrigin::ConfigReset;
        generation = diskGeneration + 1u;
        configHash = currentHash;
        sampleCount = 0;
    }

    // 运行期应用了一次配置。指纹变化才算换代: 更新指纹、generation++、清样本, 返回 true;
    // 指纹没变(同配置重复 apply)则什么都不做, 返回 false。
    bool onConfigApplied(unsigned long long currentHash) {
        if (currentHash == configHash) return false;
        configHash = currentHash;
        ++generation;
        origin = ModelOrigin::ConfigReset;
        sampleCount = 0;
        return true;
    }

    // 记录写盘结果: 成功清掉上次的 errno, 失败保留真实 errno 便于排障。
    void onPersistResult(bool ok, int err) {
        if (ok) {
            persistOk = true;
            persistErrno = 0;
        } else {
            persistOk = false;
            persistErrno = err;
        }
    }

    // 累加样本数, 饱和到 kMaxSamples(不溢出、不回绕)。
    void addSamples(unsigned n) {
        const unsigned room = (sampleCount >= kMaxSamples) ? 0u : (kMaxSamples - sampleCount);
        sampleCount += (n < room) ? n : room;
    }

    // 持久化行(含行尾 \n): "meta=<modelVersion>,<generation>,<configHash>,<origin>,<sampleCount>"
    std::string toLine() const {
        std::string out;
        out.reserve(72);
        out += "meta=";
        out += std::to_string(modelVersion);
        out += ',';
        out += std::to_string(generation);
        out += ',';
        out += std::to_string(configHash);
        out += ',';
        out += std::to_string(static_cast<unsigned>(origin));
        out += ',';
        out += std::to_string(sampleCount);
        out += '\n';
        return out;
    }

    // 解析持久化行。只恢复被持久化的子集(modelVersion/generation/configHash/origin/
    // sampleCount), persistOk/persistErrno 一律回到默认(true/0)。
    //
    // 容忍: 行首尾空白(含 \r\n)、字段两侧空白、可选的 "meta=" 前缀。
    // 拒绝(返回 false 且【完全不改动 out】): 字段数不是 5、空行、负号/小数点/字母/空格
    // 夹在数字里、数字溢出 64 位、version 不在 1..1024、generation > 1e8、origin > 4、
    // sampleCount 超出 unsigned 范围、line == nullptr。
    static bool parseLine(const char* line, ModelMeta& out) {
        if (line == nullptr) return false;

        const char* p = line;
        const char* end = line + std::strlen(line);
        while (p < end && isSpace(*p)) ++p;
        while (end > p && isSpace(end[-1])) --end;

        // 可选前缀 "meta="(toLine 会写, 手写/裁剪过的行可能没有)。
        const char kPrefix[] = "meta=";
        const std::size_t kPrefixLen = sizeof(kPrefix) - 1;
        if (static_cast<std::size_t>(end - p) >= kPrefixLen) {
            bool match = true;
            for (std::size_t i = 0; i < kPrefixLen; ++i) {
                if (p[i] != kPrefix[i]) { match = false; break; }
            }
            if (match) p += kPrefixLen;
        }

        // 切字段(最多容忍 6 个, 多于此直接判错)。
        const char* fields[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
        std::size_t lens[6] = {0, 0, 0, 0, 0, 0};
        unsigned n = 0;
        const char* fieldStart = p;
        for (;;) {
            if (n >= 6) return false;
            const char* comma = fieldStart;
            while (comma < end && *comma != ',') ++comma;
            const char* fs = fieldStart;
            const char* fe = comma;
            while (fs < fe && isSpace(*fs)) ++fs;
            while (fe > fs && isSpace(fe[-1])) --fe;
            fields[n] = fs;
            lens[n] = static_cast<std::size_t>(fe - fs);
            ++n;
            if (comma >= end) break;
            fieldStart = comma + 1;
        }
        if (n != 5) return false;

        unsigned long long v[5] = {0, 0, 0, 0, 0};
        for (unsigned i = 0; i < 5; ++i) {
            if (!parseU64(fields[i], lens[i], v[i])) return false;
        }

        if (v[0] < static_cast<unsigned long long>(kMinVersion) ||
            v[0] > static_cast<unsigned long long>(kMaxVersion)) {
            return false;
        }
        if (v[1] > static_cast<unsigned long long>(kMaxGeneration)) return false;
        if (v[3] > static_cast<unsigned long long>(kModelOriginMax)) return false;
        if (v[4] > static_cast<unsigned long long>(kMaxSamples)) return false;

        ModelMeta tmp;  // 全部字段走默认值, 只覆盖被持久化的子集
        tmp.modelVersion = static_cast<unsigned>(v[0]);
        tmp.generation = static_cast<unsigned>(v[1]);
        tmp.configHash = v[2];
        tmp.origin = static_cast<ModelOrigin>(static_cast<unsigned char>(v[3]));
        tmp.sampleCount = static_cast<unsigned>(v[4]);
        out = tmp;
        return true;
    }

private:
    static constexpr unsigned long long kMaxUnsigned = 0xFFFFFFFFULL;

    static bool isSpace(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
    }

    // 纯十进制解析, 不接受符号/进制前缀/小数点/千分位; 溢出即失败(不抛异常)。
    static bool parseU64(const char* s, std::size_t n, unsigned long long& out) {
        if (s == nullptr || n == 0) return false;
        const unsigned long long kMax = 0xFFFFFFFFFFFFFFFFULL;
        unsigned long long acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const char c = s[i];
            if (c < '0' || c > '9') return false;
            const unsigned long long d = static_cast<unsigned long long>(c - '0');
            if (acc > (kMax - d) / 10ULL) return false;  // acc*10+d 会溢出
            acc = acc * 10ULL + d;
        }
        out = acc;
        return true;
    }
};

}  // namespace kin
