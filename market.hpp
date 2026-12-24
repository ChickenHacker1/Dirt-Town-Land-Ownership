#pragma once

#include "parcels.hpp"
#include "package/land_ownership/land_ownership_api.h"

namespace land_ownership {

struct MarketState {
    bool owned;
    double balance;
    // Saved gameplay ticks, measured at 60 ticks per second.
    uint32_t tick;
    std::optional<bool> resale_override = std::nullopt;
};

struct MarketOffer {
    LO_Result result;
    LO_Quote quote;
};

uint64_t market_seed(const std::filesystem::path& site);
bool listed(const Parcel& parcel, MarketState state, uint64_t seed);
MarketOffer market_offer(const Parcel& parcel, MarketState state, uint64_t seed, LO_Action action,
                         bool force_resale = false);
bool resulting_owner(LO_Action action);

}
