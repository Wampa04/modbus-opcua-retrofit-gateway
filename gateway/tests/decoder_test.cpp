// Checks the conversion with values from the datasheet and from the Modbus slave.
// No test framework: every failure is printed, the exit code is what counts.
// The channels match the register map in config/gateway.toml; the file itself
// is checked by config_test.

#include "decoder.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <print>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

using gateway::RegisterType;
const std::array<gateway::Channel, 7> kChannels{{
    {"counter", "", 0, RegisterType::UInt16, 1.0, 0, false},
    {"runtime", "s", 1, RegisterType::UInt32Be, 1.0, 0, false},
    {"temperature", "°C", 3, RegisterType::Int16, 0.01, 2, true},
    {"accel_x", "mg", 4, RegisterType::Int16, 1.0, 0, true},
    {"accel_y", "mg", 5, RegisterType::Int16, 1.0, 0, true},
    {"accel_z", "mg", 6, RegisterType::Int16, 1.0, 0, true},
    {"vibration", "mg", 7, RegisterType::UInt16, 1.0, 0, true},
}};

const gateway::Channel& channel(std::string_view name) {
    for (const auto& c : kChannels) {
        if (c.name == name) {
            return c;
        }
    }
    std::println(stderr, "unknown channel {}", name);
    std::abort();
}

void expectValue(std::string_view name, std::optional<double> actual, double expected) {
    if (!actual || std::abs(*actual - expected) > 1e-9) {
        ++g_failures;
        std::println(stderr, "FAIL {}: expected {}, got {}", name, expected,
                     actual ? std::to_string(*actual) : "no value");
    }
}

void expectNoValue(std::string_view name, std::optional<double> actual) {
    if (actual) {
        ++g_failures;
        std::println(stderr, "FAIL {}: expected no value, got {}", name, *actual);
    }
}

}  // namespace

int main() {
    using gateway::decode;

    // One line from the Modbus slave (16 November 2026)
    const std::array<std::uint16_t, 8> regs{161, 0, 164, 2456, 1006, 65530, 214, 5};
    expectValue("counter", decode(channel("counter"), regs), 161);
    expectValue("runtime", decode(channel("runtime"), regs), 164);
    expectValue("temperature", decode(channel("temperature"), regs), 24.56);
    expectValue("accel_x", decode(channel("accel_x"), regs), 1006);
    expectValue("accel_y", decode(channel("accel_y"), regs), -6);
    expectValue("accel_z", decode(channel("accel_z"), regs), 214);
    expectValue("vibration", decode(channel("vibration"), regs), 5);

    // Datasheet: 65529 is -7 mg
    const std::array<std::uint16_t, 8> negative{0, 0, 0, 0, 0, 65529, 0, 0};
    expectValue("accel_y -7", decode(channel("accel_y"), negative), -7);

    // 32-bit runtime across the word boundary: 0x0001'0002 = 65538 s
    const std::array<std::uint16_t, 8> big{0, 1, 2, 0, 0, 0, 0, 0};
    expectValue("runtime 32 bit", decode(channel("runtime"), big), 65538);

    // 0x8000 for sensors = no value, for the counter a valid value (32768)
    const std::array<std::uint16_t, 8> marker{0x8000, 0, 0, 0x8000, 0x8000, 0, 0, 0x8000};
    expectValue("counter 0x8000", decode(channel("counter"), marker), 32768);
    expectNoValue("temperature 0x8000", decode(channel("temperature"), marker));
    expectNoValue("accel_x 0x8000", decode(channel("accel_x"), marker));
    expectNoValue("vibration 0x8000", decode(channel("vibration"), marker));

    // Block too short: no value instead of reading past the end
    const std::array<std::uint16_t, 2> shortBlock{1, 2};
    expectNoValue("short block", decode(channel("runtime"), shortBlock));

    if (g_failures == 0) {
        std::println("all decoder tests passed");
    }
    return g_failures == 0 ? 0 : 1;
}
