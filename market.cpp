#include "market.hpp"

#include <cmath>

namespace land_ownership {
namespace {

constexpr uint32_t listing_period = 60 * 60 * 10;
constexpr int64_t exact_money_limit = (1LL << 53) - 1;

uint64_t mix(uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

}

uint64_t market_seed(const std::filesystem::path& site) {
    uint64_t result = 14695981039346656037ULL;
    for (const auto c : site.native()) {
        result ^= c;
        result *= 1099511628211ULL;
    }
    return result;
}

bool listed(const Parcel& parcel, MarketState state, uint64_t seed) {
    if (state.owned) return false;
    if (parcel.sale_availability == SaleAvailability::always) return true;
    if (parcel.sale_availability != SaleAvailability::occasionally) return false;
    const uint64_t period = state.tick / listing_period;
    const uint64_t listing = (static_cast<uint64_t>(parcel.id) << 32) | period;
    return mix(seed ^ mix(listing)) % 4 == 0;
}

bool resulting_owner(LO_Action action) {
    return action == LO_BUY || action == LO_GRANT;
}

MarketOffer market_offer(const Parcel& parcel, MarketState state, uint64_t seed, LO_Action action, bool force_resale) {
    MarketOffer offer{LO_OK, {parcel.value.value_or(0), state.balance, state.balance}};
    const auto fail = [&offer](LO_Result result) {
        offer.result = result;
        return offer;
    };
    if (action == LO_GRANT || action == LO_REVOKE)
        return state.owned == resulting_owner(action) ? fail(LO_ALREADY_SET) : offer;
    if (action != LO_BUY && action != LO_SELL) return fail(LO_UNAVAILABLE);
    if (action == LO_BUY && state.owned) return fail(LO_ALREADY_OWNED);
    if (action == LO_SELL) {
        if (!state.owned) return fail(LO_NOT_OWNED);
        if (!force_resale && !parcel.allows_resale(state.resale_override)) return fail(LO_RESALE_DISABLED);
    }
    if (action == LO_BUY && !listed(parcel, state, seed)) return fail(LO_NOT_LISTED);
    if (!parcel.value) return fail(LO_NO_VALUE);
    if (*parcel.value < 0 || *parcel.value > exact_money_limit ||
        !std::isfinite(state.balance) || std::abs(state.balance) > static_cast<double>(exact_money_limit))
        return fail(LO_BALANCE_RANGE);

    const double amount = static_cast<double>(*parcel.value);
    if (action == LO_BUY && amount > 0 && state.balance < amount) return fail(LO_INSUFFICIENT_FUNDS);
    const double delta = action == LO_BUY ? -amount : amount;
    offer.quote.resulting_balance = state.balance + delta;
    if (std::abs(offer.quote.resulting_balance) > static_cast<double>(exact_money_limit) ||
        std::abs((offer.quote.resulting_balance - state.balance) - delta) > 0.005)
        return fail(LO_BALANCE_RANGE);
    return offer;
}

}
