// Conversion of raw Modbus values into meaningful measured quantities
// (Q-F1: type, sign, unit, word order; Q-F2: 0x8000 = no value).
// The register map itself is in the config file (config.hpp).
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace gateway {

// How a value is stored in the registers
enum class RegisterType {
    UInt16,    // one register, unsigned
    Int16,     // one register, two's complement
    UInt32Be,  // two registers, high word first (big endian)
};

// Number of registers a value of this type occupies
constexpr int registerWidth(RegisterType type) {
    return type == RegisterType::UInt32Be ? 2 : 1;
}

// Description of a measured quantity in the register map
struct Channel {
    std::string name;
    std::string unit;
    int offset = 0;                          // index of the (first) register in the block read
    RegisterType type = RegisterType::UInt16;
    double scale = 1.0;                      // physical value = raw value * scale
    int decimals = 0;                        // decimal places to round to
    bool noValueMarker = false;              // true: 0x8000 means "sensor delivers no value"
};

inline constexpr std::uint16_t kNoValue = 0x8000;

// Converts a measured quantity from the register block read.
// Returns std::nullopt if the sensor has no value (0x8000)
// or the block is too short for the channel.
std::optional<double> decode(const Channel& channel, std::span<const std::uint16_t> regs);

}  // namespace gateway
