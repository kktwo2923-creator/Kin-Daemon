#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace kin {

// Mali devfreq exposes Hz. Keep sub-MHz OPPs exact all the way to the writer.
using GpuHz = std::int64_t;
constexpr GpuHz kGpuHzPerMhz = 1000000;
constexpr GpuHz kMinPlausibleGpuHz = 10 * kGpuHzPerMhz;
constexpr GpuHz kMaxPlausibleGpuHz = 3000 * kGpuHzPerMhz;

inline bool gpuFreqSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline GpuHz parseGpuHz(std::string_view text) {
    while (!text.empty() && gpuFreqSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && gpuFreqSpace(text.back())) text.remove_suffix(1);
    if (text.empty()) return 0;
    GpuHz hz = 0;
    const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), hz);
    // Reject MHz/kHz text, sentinel values, malformed numbers and implausible Hz.
    return ec == std::errc{} && p == text.data() + text.size() &&
           hz >= kMinPlausibleGpuHz && hz <= kMaxPlausibleGpuHz ? hz : 0;
}

struct MaliOpps {
    GpuHz values[128]{};
    unsigned count = 0;

    bool parse(std::string_view text) {
        count = 0;
        while (!text.empty()) {
            if (gpuFreqSpace(text.front())) { text.remove_prefix(1); continue; }
            const auto end = text.find_first_of(" \t\n\r");
            const auto hz = parseGpuHz(text.substr(0, end));
            if (!hz || count == sizeof(values) / sizeof(values[0])) { count = 0; return false; }
            values[count++] = hz;
            if (end == std::string_view::npos) break;
            text.remove_prefix(end);
        }
        return count != 0;
    }

    GpuHz floor(GpuHz bound) const {
        GpuHz best = 0;
        for (unsigned i = 0; i < count; ++i)
            if (values[i] <= bound && values[i] > best) best = values[i];
        return best;
    }

    GpuHz ceil(GpuHz bound) const {
        GpuHz best = 0;
        for (unsigned i = 0; i < count; ++i)
            if (values[i] >= bound && (!best || values[i] < best)) best = values[i];
        return best;
    }
};

class MaliGpuLimitGuard {
    GpuHz ownedMax_ = 0;  // Only after our write succeeded AND exact readback confirmed it.
    GpuHz lastMaxTarget_ = 0;

public:
    // I/O callbacks address the same selected min/max nodes for reads and writes.
    // True means a corrective write succeeded, for polling cadence only.
    template<class Read, class Write>
    bool apply(int minMhz, int maxMhz, const MaliOpps& opps, Read read, Write write) {
        if (minMhz <= 0 && maxMhz <= 0) return false;
        const auto observeMax = [&] {
            const GpuHz live = read(true);
            if (live != ownedMax_) ownedMax_ = 0;
            return live;
        };
        GpuHz liveMax = observeMax();
        if (liveMax <= 0 || !opps.count) return false;

        const GpuHz maxRequest = maxMhz > 0 ? maxMhz * kGpuHzPerMhz : 0;
        const GpuHz wantedMax = maxRequest ? opps.floor(maxRequest) : 0;
        // No OPP satisfies this upper bound; do not raise min without its cap.
        if (maxRequest && !wantedMax) return false;
        // A higher target may release only our still-observed cap, never a different
        // tighter live value. Same-value writes by an external actor are indistinguishable.
        const bool releaseOwn = wantedMax > liveMax && liveMax == ownedMax_ &&
                                maxRequest > lastMaxTarget_ && lastMaxTarget_ > 0;
        const GpuHz previousTarget = lastMaxTarget_;
        if (maxRequest) lastMaxTarget_ = maxRequest;
        bool changed = false;
        const auto writeMax = [&] {
            const bool wrote = write(true, wantedMax);
            liveMax = observeMax();
            if (!wrote) {
                // Retry this same release target only while readback still proves
                // our previous cap. A different/unknown value revokes that proof.
                if (releaseOwn && ownedMax_ > 0) lastMaxTarget_ = previousTarget;
                return;
            }
            changed = true;
            // If the driver/ROM clamped it, a successful sysfs write isn't ownership.
            ownedMax_ = liveMax == wantedMax ? wantedMax : 0;
        };
        if (releaseOwn) writeMax();

        // Align min upward, but when min would conflict, the tighter ceiling wins.
        if (minMhz > 0) {
            const GpuHz liveMin = read(false);
            liveMax = observeMax(); // ROM may have reduced max while we read min.
            if (liveMax <= 0) return changed;
            const GpuHz ceiling = wantedMax && wantedMax < liveMax ? wantedMax : liveMax;
            GpuHz wantedMin = opps.ceil(minMhz * kGpuHzPerMhz);
            if (!wantedMin || wantedMin > ceiling) wantedMin = opps.floor(ceiling);
            if (wantedMin && liveMin > 0 && liveMin != wantedMin) {
                if (write(false, wantedMin)) changed = true;
                if (wantedMax) liveMax = observeMax(); // Recheck after touching min before tightening max.
            }
        }
        // Reduce min first, if managed, to avoid blocking a stricter cap. Normal
        // maintenance never writes an unknown or already-tight max.
        if (wantedMax && liveMax > wantedMax) writeMax();
        return changed;
    }
};

} // namespace kin
