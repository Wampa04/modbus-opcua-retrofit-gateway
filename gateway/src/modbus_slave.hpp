// Connection to a Modbus TCP slave with its own response timeout,
// failure detection and automatic reconnection (Q-Z1 to Q-Z3, L-Z5).
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

struct _modbus;

namespace gateway {

enum class ReadResult {
    Ok,
    ConnectionError,  // no response or connection lost
    Exception,        // slave responds with an exception code
};

enum class SlaveState {
    Online,
    Offline,  // several consecutive polls without a response
};

class ModbusSlave {
public:
    ModbusSlave(std::string host, int port, int unitId, std::chrono::milliseconds responseTimeout,
                int failuresUntilOffline);
    ~ModbusSlave();

    ModbusSlave(const ModbusSlave&) = delete;
    ModbusSlave& operator=(const ModbusSlave&) = delete;

    // Reads input registers in one request (FC 04). Connects first if needed;
    // after a connection error the connection is closed, not reused.
    ReadResult readInputRegisters(int firstRegister, std::span<std::uint16_t> out);

    SlaveState state() const { return state_; }
    int consecutiveFailures() const { return consecutiveFailures_; }
    // Text of the last error (libmodbus or exception code)
    const std::string& lastError() const { return lastError_; }
    const std::string& host() const { return host_; }
    int port() const { return port_; }

private:
    bool ensureConnected();
    void disconnect();
    void recordFailure();

    std::string host_;
    int port_;
    int unitId_;
    std::chrono::milliseconds responseTimeout_;
    int failuresUntilOffline_;

    struct ContextDeleter {
        void operator()(_modbus* ctx) const;
    };
    std::unique_ptr<_modbus, ContextDeleter> ctx_;
    bool connected_ = false;

    SlaveState state_ = SlaveState::Online;
    int consecutiveFailures_ = 0;
    std::string lastError_;
};

const char* toString(SlaveState state);

}  // namespace gateway
