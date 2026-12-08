#pragma once
#include <algorithm>
#include <charconv>
#include <string_view>
#include <vector>

namespace kin {
inline constexpr std::string_view kCpuFreqWhitespace = " \t\r\n";
inline int cpuKHz(std::string_view text) {
    const auto first = text.find_first_not_of(kCpuFreqWhitespace);
    if (first == text.npos) return -1;
    text = text.substr(first, text.find_last_not_of(kCpuFreqWhitespace) - first + 1);
    int value = -1;
    const auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), value);
    return err == std::errc{} && end == text.data() + text.size() && value >= 0 ? value : -1;
}

// An incomplete or malformed hardware table is worse than doing no alignment.
inline std::vector<int> parseCpuOpps(std::string_view text) {
    std::vector<int> result;
    while (!text.empty()) {
        const auto first = text.find_first_not_of(kCpuFreqWhitespace);
        if (first == text.npos) break;
        text.remove_prefix(first);
        const auto sep = text.find_first_of(kCpuFreqWhitespace);
        const int khz = cpuKHz(text.substr(0, sep));
        if (khz <= 0 || khz >= 10'000'000 || result.size() >= 512) return {};
        result.push_back(khz);
        if (sep == text.npos) break;
        text.remove_prefix(sep);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

struct CpuLimits {
    int minKHz, maxKHz;   // -1 absent; preserve legacy 0 sentinels
    bool operator==(const CpuLimits&) const = default;
};

inline CpuLimits alignCpuLimits(const std::vector<int>& sorted, int minKHz, int maxKHz) {
    if (!sorted.empty()) {
        if (maxKHz > 0) {
            auto ceil = std::upper_bound(sorted.begin(), sorted.end(), maxKHz);
            maxKHz = ceil == sorted.begin() ? sorted.front() : *--ceil;
        }
        if (minKHz > 0) {
            auto floor = std::lower_bound(sorted.begin(), sorted.end(), minKHz);
            minKHz = floor == sorted.end() ? sorted.back() : *floor;
        }
    }
    if (minKHz > 0 && maxKHz > 0 && minKHz > maxKHz) minKHz = maxKHz;
    return {minKHz, maxKHz};
}

enum class CpuCapAction {
    Invalid, Unreadable, AtTarget, ExternalLower, FloorConflict,
    Tighten, RelaxOwned, WriteFailed, WriteMismatch,
};
struct CpuCapResult {
    CpuCapAction action;
    int readback;
    bool attempted = false;
    bool wrote = false;   // writer succeeded and requested value was confirmed by reread
};

class OwnedCpuCap {
public:
    void reset() noexcept { confirmed_ = -1; }
    void observed(int live) noexcept { if (live != confirmed_) reset(); }
    void wroteAndReadBack(int target, int after) noexcept {
        confirmed_ = target > 0 && target == after ? target : -1;
    }

    // Always compare the CURRENT node and current OPP. Never infer that an old low
    // readback still satisfies a newer, tighter cap. An observed mismatched value
    // gives no proof of ownership; don't raise it. A verified last write may be
    // relaxed only when the node still equals that write (not proof of external identity).
    template<class Read, class Write>
    CpuCapResult enforce(int target, int floor, Read read, Write write, bool relaxOwned = true) {
        if (target <= 0) { reset(); return {CpuCapAction::Invalid, -1}; }
        const int live = read();
        if (live != confirmed_) reset();
        if (live <= 0) return {CpuCapAction::Unreadable, live};
        if (live == target) return {CpuCapAction::AtTarget, live};
        if (live < target && (!relaxOwned || confirmed_ != live))
            return {CpuCapAction::ExternalLower, live};
        if (floor > target) return {CpuCapAction::FloorConflict, live};
        const auto action = live > target ? CpuCapAction::Tighten : CpuCapAction::RelaxOwned;
        const int ownedBefore = confirmed_;
        reset();
        const bool accepted = write(target);
        const int after = read();
        if (!accepted || after != target) {
            if (ownedBefore > 0 && after == ownedBefore) confirmed_ = ownedBefore;
            return {accepted ? CpuCapAction::WriteMismatch : CpuCapAction::WriteFailed, after, true};
        }
        confirmed_ = target;
        return {action, after, true, true};
    }
private:
    int confirmed_ = -1;
};
}  // namespace kin
