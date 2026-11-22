#include "decoder.hpp"

#include <bit>
#include <cmath>

namespace gateway {

std::optional<double> decode(const Channel& channel, std::span<const std::uint16_t> regs) {
    const auto offset = static_cast<std::size_t>(channel.offset);
    const std::size_t width = channel.type == RegisterType::UInt32Be ? 2 : 1;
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
            // Zweierkomplement: 65529 wird zu -7
            raw = std::bit_cast<std::int16_t>(first);
            break;
        case RegisterType::UInt32Be:
            // Oberes Wort im ersten, unteres im zweiten Register
            raw = (static_cast<std::uint32_t>(first) << 16) | regs[offset + 1];
            break;
    }
    // Auf die Auflösung des Kanals runden, damit z. B. 2456 * 0.01 genau als 24.56 erscheint
    const double factor = std::pow(10.0, channel.decimals);
    return std::round(raw * channel.scale * factor) / factor;
}

}  // namespace gateway
