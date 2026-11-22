// Retrofit-Gateway: liest zyklisch die Input Register eines Modbus-Slaves und stellt
// die umgerechneten Messgrößen über einen OPC-UA-Server bereit. Slave und Registerbelegung
// stehen in einer TOML-Datei (config.hpp). Die Abfrage läuft in einem eigenen Thread,
// damit eine Zeitüberschreitung den Server nicht aufhält.

#include "config.hpp"
#include "decoder.hpp"
#include "modbus_slave.hpp"
#include "opcua_server.hpp"
#include "value_store.hpp"

#include <open62541/types.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <print>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

// Wird von Strg+C gesetzt; der Server prüft ihn in seiner Schleife, der Abfrage-Thread ebenso
volatile UA_Boolean g_running = true;

void handleSignal(int /*signal*/) { g_running = false; }

// Ortszeit mit Millisekunden, damit sich Ausfall und Wiederkehr zeitlich auswerten lassen
std::string timestamp() {
    const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    return std::format("{:%H:%M:%S}", std::chrono::zoned_time{std::chrono::current_zone(), now});
}

std::string formatValues(const gateway::SlaveConfig& slave, std::span<const std::uint16_t> regs) {
    std::string line;
    for (const auto& channel : slave.channels) {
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

// Fragt den Slave im festen Takt ab und legt jedes Ergebnis im ValueStore ab
void pollLoop(const gateway::SlaveConfig& config, gateway::ModbusSlave& slave,
              gateway::ValueStore& store) {
    std::vector<std::uint16_t> regs(static_cast<std::size_t>(config.registerCount));
    auto nextPoll = std::chrono::steady_clock::now();

    while (g_running) {
        const auto stateBefore = slave.state();
        const int failuresBefore = slave.consecutiveFailures();

        // Alle Register in einer Anfrage lesen (Funktionscode 04, Q-P1)
        const auto result = slave.readInputRegisters(config.firstRegister, regs);

        switch (result) {
            case gateway::ReadResult::Ok:
                store.storeGood(regs, UA_DateTime_now());
                if (failuresBefore > 0) {
                    std::println("[{}] slave {} again after {} missed polls", timestamp(),
                                 gateway::toString(slave.state()), failuresBefore);
                }
                std::println("[{}] {}", timestamp(), formatValues(config, regs));
                break;

            case gateway::ReadResult::Exception:
                store.storeQuality(gateway::SampleQuality::DeviceError);
                std::println("[{}] warning: slave answered with {}", timestamp(), slave.lastError());
                break;

            case gateway::ReadResult::ConnectionError:
                store.storeQuality(slave.state() == gateway::SlaveState::Offline
                                       ? gateway::SampleQuality::NoCommunication
                                       : gateway::SampleQuality::LastUsable);
                if (stateBefore == gateway::SlaveState::Online) {
                    std::println("[{}] warning: no response ({}/{}): {}", timestamp(),
                                 slave.consecutiveFailures(), config.failuresUntilOffline,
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
        nextPoll += config.pollInterval;
        const auto now = std::chrono::steady_clock::now();
        if (nextPoll < now) {
            nextPoll = now;
        }
        std::this_thread::sleep_until(nextPoll);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    // Schreiben auf eine vom Slave geschlossene Verbindung darf das Programm nicht beenden
    std::signal(SIGPIPE, SIG_IGN);

    if (argc > 2) {
        std::println(stderr, "usage: {} [config.toml]", argv[0]);
        return 2;
    }
    // Ohne Argument die Datei im Quellordner (GATEWAY_DEFAULT_CONFIG kommt aus CMake)
    const std::filesystem::path configPath = argc == 2 ? argv[1] : GATEWAY_DEFAULT_CONFIG;

    try {
        const gateway::GatewayConfig config = gateway::loadConfig(configPath);
        if (config.slaves.size() != 1) {
            throw gateway::ConfigError(std::format(
                "{}: {} [[slave]] blocks configured, this gateway polls exactly one",
                configPath.string(), config.slaves.size()));
        }
        const gateway::SlaveConfig& slaveConfig = config.slaves.front();

        gateway::ValueStore store;
        gateway::ModbusSlave slave{slaveConfig.host, slaveConfig.port, slaveConfig.unitId,
                                   slaveConfig.responseTimeout, slaveConfig.failuresUntilOffline};
        gateway::OpcUaServer server{store, slaveConfig, config.opcUaPort};

        std::println("[{}] config {}", timestamp(), configPath.string());
        std::println("[{}] polling {} at {}:{} (unit {}, input registers {} to {}) every {} ms, "
                     "timeout {} ms",
                     timestamp(), slaveConfig.name, slaveConfig.host, slaveConfig.port,
                     slaveConfig.unitId, slaveConfig.firstRegister,
                     slaveConfig.firstRegister + slaveConfig.registerCount - 1,
                     slaveConfig.pollInterval.count(), slaveConfig.responseTimeout.count());
        std::println("[{}] OPC UA server on port {}", timestamp(), config.opcUaPort);

        std::thread poller{pollLoop, std::cref(slaveConfig), std::ref(slave), std::ref(store)};
        const UA_StatusCode status = server.run(g_running);
        g_running = false;
        poller.join();

        std::println("[{}] stopped", timestamp());
        return status == UA_STATUSCODE_GOOD ? 0 : 1;
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
}
