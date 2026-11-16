// Liest zyklisch die Input Register 0 bis 7 des Modbus-Slaves und gibt die
// umgerechneten Messgrößen aus. Fällt der Slave aus, erkennt das Gateway das
// und verbindet sich selbstständig neu.

#include "decoder.hpp"
#include "modbus_slave.hpp"

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <format>
#include <print>
#include <span>
#include <string>
#include <thread>

namespace {

// Verbindungsdaten des Modbus-Slaves
constexpr const char* kSlaveIp = "192.168.0.120";
constexpr int kSlavePort = 502;
constexpr int kUnitId = 1;
constexpr int kFirstRegister = 0;

constexpr auto kPollInterval = std::chrono::milliseconds(1000);
// Kurz gegenüber dem Abfragetakt, damit ein Ausfall im selben Zyklus auffällt (Q-Z1)
constexpr auto kResponseTimeout = std::chrono::milliseconds(500);
// Ausfall gilt nach drei aufeinanderfolgenden ausbleibenden Antworten als erkannt (L-Z5)
constexpr int kFailuresUntilOffline = 3;

// Wird von Strg+C gesetzt, damit die Schleife sauber endet
volatile std::sig_atomic_t g_running = 1;

void handleSignal(int /*signal*/) { g_running = 0; }

// Ortszeit mit Millisekunden, damit sich Ausfall und Wiederkehr zeitlich auswerten lassen
std::string timestamp() {
    const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    return std::format("{:%H:%M:%S}", std::chrono::zoned_time{std::chrono::current_zone(), now});
}

std::string formatValues(std::span<const std::uint16_t> regs) {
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
    return line;
}

}  // namespace

int main() {
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    // Schreiben auf eine vom Slave geschlossene Verbindung darf das Programm nicht beenden
    std::signal(SIGPIPE, SIG_IGN);

    gateway::ModbusSlave slave{kSlaveIp, kSlavePort, kUnitId, kResponseTimeout,
                               kFailuresUntilOffline};
    std::println("[{}] polling {}:{} (unit {}) every {} ms, timeout {} ms", timestamp(), kSlaveIp,
                 kSlavePort, kUnitId, kPollInterval.count(), kResponseTimeout.count());

    std::array<std::uint16_t, gateway::kRegisterCount> regs{};
    auto nextPoll = std::chrono::steady_clock::now();

    while (g_running) {
        const auto stateBefore = slave.state();
        const int failuresBefore = slave.consecutiveFailures();

        // Alle Register in einer Anfrage lesen (Funktionscode 04, Q-P1)
        const auto result = slave.readInputRegisters(kFirstRegister, regs);

        switch (result) {
            case gateway::ReadResult::Ok:
                if (failuresBefore > 0) {
                    std::println("[{}] slave {} again after {} missed polls", timestamp(),
                                 gateway::toString(slave.state()), failuresBefore);
                }
                std::println("[{}] {}", timestamp(), formatValues(regs));
                break;

            case gateway::ReadResult::Exception:
                std::println("[{}] warning: slave answered with {}", timestamp(), slave.lastError());
                break;

            case gateway::ReadResult::ConnectionError:
                if (stateBefore == gateway::SlaveState::Online) {
                    std::println("[{}] warning: no response ({}/{}): {}", timestamp(),
                                 slave.consecutiveFailures(), kFailuresUntilOffline,
                                 slave.lastError());
                }
                if (stateBefore == gateway::SlaveState::Online &&
                    slave.state() == gateway::SlaveState::Offline) {
                    std::println("[{}] slave offline, reconnecting every poll", timestamp());
                }
                break;
        }

        // Fester Takt: die nächste Abfrage startet einen Takt nach der vorigen, nicht nach
        // deren Ende. Hat eine Abfrage länger gedauert, wird nicht nachgeholt.
        nextPoll += kPollInterval;
        const auto now = std::chrono::steady_clock::now();
        if (nextPoll < now) {
            nextPoll = now;
        }
        std::this_thread::sleep_until(nextPoll);
    }

    std::println("[{}] stopped", timestamp());
    return 0;
}