// Retrofit gateway: cyclically reads the input registers of the Modbus slaves and exposes
// the converted quantities through an OPC UA server. Slaves and register maps are in a
// TOML file (config.hpp). Each slave is polled in its own thread so that a failed slave
// holds up neither the others nor the server (Q-K1, L-Z2).

#include "config.hpp"
#include "decoder.hpp"
#include "modbus_slave.hpp"
#include "opcua_server.hpp"
#include "value_store.hpp"

#include <open62541/types.h>

#include <chrono>
#include <cstddef>
#include <csignal>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

// Set by Ctrl+C; the server checks it in its loop, and so do the polling threads
volatile UA_Boolean g_running = true;

void handleSignal(int /*signal*/) { g_running = false; }

// Local time with milliseconds so that failure and recovery can be analysed over time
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

// Everything that belongs to polling one slave
struct SlaveRuntime {
    explicit SlaveRuntime(const gateway::SlaveConfig& slaveConfig)
        : config(slaveConfig),
          modbus{slaveConfig.host, slaveConfig.port, slaveConfig.unitId,
                 slaveConfig.responseTimeout, slaveConfig.failuresUntilOffline} {}

    const gateway::SlaveConfig& config;
    gateway::ValueStore store;
    gateway::ModbusSlave modbus;
};

// Polls a slave at a fixed rate, stores every result in its ValueStore and immediately
// writes the new state into the slave's OPC UA variables
void pollLoop(SlaveRuntime& runtime, gateway::OpcUaServer& server, std::size_t index,
              bool logValues) {
    const gateway::SlaveConfig& config = runtime.config;
    gateway::ModbusSlave& slave = runtime.modbus;
    std::vector<std::uint16_t> regs(static_cast<std::size_t>(config.registerCount));
    auto nextPoll = std::chrono::steady_clock::now();

    while (g_running) {
        const auto stateBefore = slave.state();
        const int failuresBefore = slave.consecutiveFailures();

        // Read all registers in one request (function code 04, Q-P1)
        const auto result = slave.readInputRegisters(config.firstRegister, regs);

        switch (result) {
            case gateway::ReadResult::Ok:
                runtime.store.storeGood(regs, UA_DateTime_now());
                if (failuresBefore > 0) {
                    std::println("[{}] {}: slave {} again after {} missed polls", timestamp(),
                                 config.name, gateway::toString(slave.state()), failuresBefore);
                }
                if (logValues) {
                    std::println("[{}] {}: {}", timestamp(), config.name,
                                 formatValues(config, regs));
                }
                break;

            case gateway::ReadResult::Exception:
                runtime.store.storeQuality(gateway::SampleQuality::DeviceError);
                std::println("[{}] {}: warning: slave answered with {}", timestamp(), config.name,
                             slave.lastError());
                break;

            case gateway::ReadResult::ConnectionError:
                runtime.store.storeQuality(slave.state() == gateway::SlaveState::Offline
                                               ? gateway::SampleQuality::NoCommunication
                                               : gateway::SampleQuality::LastUsable);
                if (stateBefore == gateway::SlaveState::Online) {
                    std::println("[{}] {}: warning: no response ({}/{}): {}", timestamp(),
                                 config.name, slave.consecutiveFailures(),
                                 config.failuresUntilOffline, slave.lastError());
                }
                if (stateBefore == gateway::SlaveState::Online &&
                    slave.state() == gateway::SlaveState::Offline) {
                    std::println("[{}] {}: slave offline, reconnecting every poll", timestamp(),
                                 config.name);
                }
                break;
        }

        const UA_StatusCode written = server.update(index, runtime.store.get());
        if (written != UA_STATUSCODE_GOOD) {
            std::println("[{}] {}: warning: updating OPC UA variables failed: {}", timestamp(),
                         config.name, UA_StatusCode_name(written));
        }

        // Fixed rate: the next poll starts one interval after the previous one started, not
        // after it ended. If a poll took longer, missed polls are not made up.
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
    // Writing to a connection closed by the slave must not terminate the program
    std::signal(SIGPIPE, SIG_IGN);

    if (argc > 2) {
        std::println(stderr, "usage: {} [config.toml]", argv[0]);
        return 2;
    }
    // Without an argument, the file in the source folder (GATEWAY_DEFAULT_CONFIG comes from CMake)
    const std::filesystem::path configPath = argc == 2 ? argv[1] : GATEWAY_DEFAULT_CONFIG;

    try {
        const gateway::GatewayConfig config = gateway::loadConfig(configPath);
        std::println("[{}] config {} with {} slave(s)", timestamp(), configPath.string(),
                     config.slaves.size());

        // unique_ptr because the polling threads hold references to the entries
        std::vector<std::unique_ptr<SlaveRuntime>> runtimes;
        for (const auto& slaveConfig : config.slaves) {
            runtimes.push_back(std::make_unique<SlaveRuntime>(slaveConfig));
            std::println("[{}] {}: polling {}:{} (unit {}, input registers {} to {}) every {} ms, "
                         "timeout {} ms",
                         timestamp(), slaveConfig.name, slaveConfig.host, slaveConfig.port,
                         slaveConfig.unitId, slaveConfig.firstRegister,
                         slaveConfig.firstRegister + slaveConfig.registerCount - 1,
                         slaveConfig.pollInterval.count(), slaveConfig.responseTimeout.count());
        }

        gateway::OpcUaServer server{config.slaves, config.opcua};
        std::println("[{}] OPC UA server on port {}, minimum publishing interval {} ms, "
                     "maximum queue size {}",
                     timestamp(), config.opcua.port, config.opcua.minPublishingIntervalMs,
                     config.opcua.maxQueueSize);
        std::println("[{}] OPC UA endpoints: Aes256_Sha256_RsaPss, Aes128_Sha256_RsaOaep, "
                     "Basic256Sha256 (SignAndEncrypt), user name and password, read-only",
                     timestamp());
        if (config.opcua.security.allowUnencrypted) {
            std::println("[{}] warning: endpoint without security enabled "
                         "(opcua.security.allow_unencrypted), for measurements only",
                         timestamp());
        }
        if (!config.logValues) {
            std::println("[{}] value lines off (log.values = false)", timestamp());
        }

        std::vector<std::thread> pollers;
        pollers.reserve(runtimes.size());
        for (std::size_t i = 0; i < runtimes.size(); ++i) {
            pollers.emplace_back(pollLoop, std::ref(*runtimes[i]), std::ref(server), i,
                                 config.logValues);
        }

        const UA_StatusCode status = server.run(g_running);
        g_running = false;
        for (auto& poller : pollers) {
            poller.join();
        }

        std::println("[{}] stopped", timestamp());
        return status == UA_STATUSCODE_GOOD ? 0 : 1;
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 1;
    }
}
