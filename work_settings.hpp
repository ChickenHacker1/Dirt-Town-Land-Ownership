#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <string_view>

namespace land_ownership {

enum class WorkPolicy { allow, block, fine };

struct WorkPolicyOption {
    WorkPolicy policy;
    const char* setting;
    const char* label;
    const char* description;
};

inline constexpr std::array work_policies{
    WorkPolicyOption{WorkPolicy::allow, "allow", "Allow", "Allow digging and filling without parcel access."},
    WorkPolicyOption{WorkPolicy::block, "block", "Block", "Block digging and settled deposits without parcel access."},
    WorkPolicyOption{WorkPolicy::fine, "fine", "Fine", "Fine unrepaired digging or filling after five minutes of play."},
};

inline const WorkPolicyOption& work_policy_option(WorkPolicy policy) {
    for (const auto& option : work_policies)
        if (option.policy == policy) return option;
    return work_policies.front();
}

inline constexpr double fine_limit = 100'000.0;
inline constexpr double negligible_volume = 0.000001;

struct FineRates {
    double tolerance = 3.0;
    double base = 500.0;
    double tenfold_volume = 4.0;

    double assess(double volume) const;
};

inline double FineRates::assess(double volume) const {
    if (volume <= tolerance + negligible_volume) return 0.0;
    const double growth = (std::max)(0.0, volume - tolerance - 1.0) / tenfold_volume;
    const double capped_growth = (std::min)(growth, std::log10(fine_limit / base));
    return std::round(base * std::pow(10.0, capped_growth));
}

struct FineRateSetting {
    const char* key;
    const char* label;
    const char* help;
    double FineRates::*value;
    double min;
    double max;
};

inline constexpr std::array fine_rate_settings{
    FineRateSetting{"tolerance_m3", "Volume tolerance (m³)",
                    "Unrepaired volume allowed per parcel and per direction before a fine applies.",
                    &FineRates::tolerance, 0.0, 10'000.0},
    FineRateSetting{"base", "Base fine ($)",
                    "Charge for the first cubic metre above the tolerance.",
                    &FineRates::base, 1.0, 100'000.0},
    FineRateSetting{"tenfold_volume_m3", "Volume for 10× fine (m³)",
                    "Each additional amount multiplies the fine by ten. Smaller values make fines rise faster.",
                    &FineRates::tenfold_volume, 0.01, 10'000.0},
};

inline bool valid_fine_rate(double value, const FineRateSetting& setting) {
    return std::isfinite(value) && value >= setting.min && value <= setting.max;
}

using FineRateText = std::array<char, 32>;

inline FineRateText fine_rate_text(double value) {
    FineRateText text{};
    const auto result = std::to_chars(text.data(), text.data() + text.size() - 1, value);
    if (result.ec != std::errc{}) text[0] = '\0';
    return text;
}

inline std::optional<double> parse_volume_or_rate(std::string_view text) {
    if (text.empty()) return {};
    double value = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value) || value < 0.0) return {};
    return value;
}

inline std::optional<double> parse_fine_rate(std::string_view text, const FineRateSetting& setting) {
    const auto amount = parse_volume_or_rate(text);
    if (!amount || !valid_fine_rate(*amount, setting)) return {};
    return amount;
}

}
