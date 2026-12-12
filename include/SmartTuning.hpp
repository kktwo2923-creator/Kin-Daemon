#pragma once

#include "Json/json.h"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <cstddef>

namespace kin {

inline constexpr int kSmartTuningProtocol = 2;
inline constexpr std::int64_t kDefaultBatteryBias = 0;
inline constexpr int kDefaultLearnRate = 80;
inline constexpr int kAutoLearnProgress = -1;

// A whole base-10 integer, not a float, hex value or prefix of a longer token.
// from_chars is exact (including above 2^53) and rejects signed-64 overflow.
inline bool readSmartDecimal(std::string_view text, std::int64_t min, std::int64_t max,
                             std::int64_t& out) noexcept {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == text.npos) return false;
    text = text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
    std::int64_t value = 0;
    const auto end = text.data() + text.size();
    const auto decoded = std::from_chars(text.data(), end, value, 10);
    if (decoded.ec != std::errc{} || decoded.ptr != end || value < min || value > max)
        return false;
    out = value;
    return true;
}

template<class Node>
bool readSmartConfigInteger(const Node& field, std::int64_t min, std::int64_t max,
                            std::int64_t& out) {
    const auto token = field.number_text();
    if (token.size() > 0)
        return readSmartDecimal({token.begin(), static_cast<std::size_t>(token.size())}, min, max, out);
    try {
        const auto text = field.template get<qlib::string_t>();
        return readSmartDecimal({text.data(), static_cast<std::size_t>(text.size())}, min, max, out);
    } catch (...) { return false; }
}

inline int smartAutoWeight(int confModel) noexcept {
    const int conf = std::clamp(confModel, 0, 1000);
    if (conf < 350) return 250;
    if (conf < 650) return 250 + 350 * (conf - 350) / 300;
    return 600 + 400 * (conf - 650) / 350;
}

inline int saturateSmartAlpha(std::int64_t a) noexcept {
    return static_cast<int>(std::clamp<std::int64_t>(a,
        std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
}

inline int addSmartAlpha(int alpha, int shift) noexcept {
    return saturateSmartAlpha(static_cast<std::int64_t>(alpha) + shift);
}

// Manual progress weights either sign of learned evidence around neutral 500.
// Do not feed the resulting alpha or manual weight back into the model.
inline int smartTunedAlpha(int raw, int confModel, int progress, std::int64_t bias,
                          int exploration = 0) noexcept {
    const int weight = progress == kAutoLearnProgress ? smartAutoWeight(confModel)
                                                     : std::clamp(progress, 0, 1000);
    const std::int64_t a = 500 + (static_cast<std::int64_t>(raw) - 500) * weight / 1000
                         + exploration;
    // Saturate before adding: a legal INT64_MAX bias must never wrap or turn pro-performance.
    if (bias > static_cast<std::int64_t>(std::numeric_limits<int>::max()) - a)
        return std::numeric_limits<int>::max();
    return saturateSmartAlpha(a + std::max<std::int64_t>(0, bias));
}

inline std::string smartTuningProtocolField() {
    return "smart_tuning_protocol=" + std::to_string(kSmartTuningProtocol) + "\n";
}

inline std::string smartTuningStatusFields(std::int64_t bias, int rate, int progress, int confModel) {
    return smartTuningProtocolField() + "battery_bias=" + std::to_string(bias) +
           "\nlearn_rate=" + std::to_string(rate) + "\nlearn_progress=" + std::to_string(progress) +
           "\nlearning_weight=" + std::to_string(progress < 0 ? smartAutoWeight(confModel) : progress) +
           "\nconf_model=" + std::to_string(confModel) + "\n";
}

} // namespace kin
