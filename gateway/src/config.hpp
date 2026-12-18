// Gateway configuration from a TOML file: OPC UA server with security, log output,
// slaves and their register maps. Slaves and register maps can thus be added or swapped
// without changing the code (L-K2); poll interval configurable per slave (Q-P2).
#pragma once

#include "decoder.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace gateway {

struct SlaveConfig {
    std::string name;  // appears as an object in the OPC UA address space
    std::string host;
    int port = 502;
    int unitId = 1;
    std::chrono::milliseconds pollInterval{1000};
    std::chrono::milliseconds responseTimeout{500};
    int failuresUntilOffline = 3;
    int firstRegister = 0;   // first input register of the block
    int registerCount = 0;   // length of the block, read in one request (Q-P1)
    std::vector<Channel> channels;
};

// Security of the OPC UA server. The files live outside the repository; a path starting with
// "~/" starts in the home directory, a relative path at the folder of the config file.
struct SecurityConfig {
    std::filesystem::path certificate;     // server certificate (DER), with ApplicationUri in the SAN
    std::filesystem::path privateKey;      // its private key, readable by the owner only
    std::filesystem::path trustedClients;  // folder with the certificates of allowed clients
    std::filesystem::path users;           // users with passwords (loadUsers), readable by the owner only
    // Additional endpoint without signing and encryption, only for measuring the
    // encryption overhead (L-S4)
    bool allowUnencrypted = false;
};

struct OpcUaConfig {
    std::uint16_t port = 4840;
    // Lower bound for the publishing interval of subscriptions; sets the floor for latency (L-P1)
    double minPublishingIntervalMs = 100.0;
    // Upper bound for the queue per monitored variable; determines how long the gateway
    // buffers notifications for a client that does not fetch them (L-Z5)
    std::uint32_t maxQueueSize = 100;
    SecurityConfig security;
};

struct UserLogin {
    std::string name;
    std::string password;
};

struct GatewayConfig {
    OpcUaConfig opcua;
    std::vector<SlaveConfig> slaves;
    bool logValues = true;  // print every value line read; can be switched off for measurement runs
};

// Error in the configuration; the message names file, line and key
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Reads and validates the config file; throws ConfigError
GatewayConfig loadConfig(const std::filesystem::path& path);

// Like loadConfig, but from a string; sourceName appears in the error messages,
// relative paths start at baseDir
GatewayConfig parseConfig(std::string_view text, std::string_view sourceName,
                          const std::filesystem::path& baseDir = {});

// Reads the users file: one or more [[user]] with name and password. Throws ConfigError,
// also if the file is readable by group or others.
std::vector<UserLogin> loadUsers(const std::filesystem::path& path);

// Throws ConfigError if the file is missing or group or others have permissions on it
// (for passwords and private keys)
void requireOwnerOnly(const std::filesystem::path& path, std::string_view what);

}  // namespace gateway
