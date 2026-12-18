#include "decoder.hpp"

#include <bit>
#include <cmath>

namespace gateway {

std::optional<double> decode(const Channel& channel, std::span<const std::uint16_t> regs) {
    const auto offset = static_cast<std::size_t>(channel.offset);
    const auto width = static_cast<std::size_t>(registerWidth(channel.type));
    if (channel.offset < 0 || offset + width > regs.size()) {
        return std::nullopt;
    }

    const std::uint16_t first = regs[offset];
    if (channel.noValueMarker && first == kNoValue) {
        return std::nullopt;
    }

    double raw = 0.0;
    switch (channel.type) {
        case RegisterType::UInt16:
            raw = first;
            break;
        case RegisterType::Int16:
            // Two's complement: 65529 becomes -7
            raw = std::bit_cast<std::int16_t>(first);
            break;
        case RegisterType::UInt32Be:
            // High word in the first register, low word in the second
            raw = (static_cast<std::uint32_t>(first) << 16) | regs[offset + 1];
            break;
    }
    // Round to the channel's resolution so that e.g. 2456 * 0.01 appears exactly as 24.56
    const double factor = std::pow(10.0, channel.decimals);
    return std::round(raw * channel.scale * factor) / factor;
}

}  // namespace gateway
