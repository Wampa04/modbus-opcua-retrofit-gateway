// Liest zyklisch die Input Register 0 bis 7 des Modbus-Slaves
// und gibt die umgerechneten Messgrößen aus.

#include "decoder.hpp"

#include <modbus.h>

#include <array>
#include <format>
#include <string>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <memory>
#include <print>
#include <thread>

namespace {

// Verbindungsdaten des Modbus-Slaves
constexpr const char* kSlaveIp = "192.168.0.120";
constexpr int kSlavePort = 502;
constexpr int kUnitId = 1;
constexpr int kFirstRegister = 0;
constexpr auto kPollInterval = std::chrono::seconds(1);

// Wird von Strg+C gesetzt, damit die Schleife sauber endet
volatile std::sig_atomic_t g_running = 1;

void handleSignal(int /*signal*/) { g_running = 0; }

// Gibt den libmodbus-Kontext automatisch frei (schließt vorher die Verbindung)
struct ModbusDeleter {
    void operator()(modbus_t* ctx) const {
        modbus_close(ctx);
        modbus_free(ctx);
    }
};
using ModbusPtr = std::unique_ptr<modbus_t, ModbusDeleter>;

}  // namespace

int main() {
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    ModbusPtr ctx{modbus_new_tcp(kSlaveIp, kSlavePort)};
    if (!ctx) {
        std::println(stderr, "error: modbus_new_tcp failed: {}", modbus_strerror(errno));
        return 1;
    }
    modbus_set_slave(ctx.get(), kUnitId);

    if (modbus_connect(ctx.get()) == -1) {
        std::println(stderr, "error: connect to {}:{} failed: {}", kSlaveIp, kSlavePort,
                     modbus_strerror(errno));
        return 1;
    }
    std::println("connected to {}:{} (unit {})", kSlaveIp, kSlavePort, kUnitId);

    std::array<std::uint16_t, gateway::kRegisterCount> regs{};
    auto nextPoll = std::chrono::steady_clock::now();

    while (g_running) {
        // Alle 8 Register in einer Anfrage lesen (Funktionscode 04, Q-P1)
        const int n = modbus_read_input_registers(ctx.get(), kFirstRegister, gateway::kRegisterCount,
                                                  regs.data());
        if (n == -1) {
            std::println(stderr, "error: read failed: {}", modbus_strerror(errno));
            return 1;
        }

        // Jede Messgröße umrechnen; fehlt der Wert, steht „no value“ statt einer Zahl
        std::string line;
        for (const auto& channel : gateway::kChannels) {
            const auto value = gateway::decode(channel, regs);
            if (!line.empty()) {
                line += " | ";
            }
            if (value) {
                line += std::format("{}={:.{}f}", channel.name, *value, channel.decimals);
                if (!channel.unit.empty()) {
                    line += std::format(" {}", channel.unit);
                }
            } else {
                line += std::format("{}=no value", channel.name);
            }
        }
        std::println("{}", line);

        // Fester Takt: die nächste Abfrage startet 1 s nach der vorigen, nicht nach deren Ende
        nextPoll += kPollInterval;
        std::this_thread::sleep_until(nextPoll);
    }

    std::println("stopped");
    return 0;
}