#include "modbus_slave.hpp"

#include <modbus.h>

#include <cerrno>
#include <format>
#include <utility>

namespace gateway {

namespace {

// libmodbus reports the slave's exception codes as errno from MODBUS_ENOBASE upward
bool isModbusException(int error) {
    return error >= EMBXILFUN && error <= EMBXGTAR;
}

}  // namespace

void ModbusSlave::ContextDeleter::operator()(_modbus* ctx) const {
    modbus_close(ctx);
    modbus_free(ctx);
}

ModbusSlave::ModbusSlave(std::string host, int port, int unitId,
                         std::chrono::milliseconds responseTimeout, int failuresUntilOffline)
    : host_(std::move(host)),
      port_(port),
      unitId_(unitId),
      responseTimeout_(responseTimeout),
      failuresUntilOffline_(failuresUntilOffline) {}

ModbusSlave::~ModbusSlave() = default;

bool ModbusSlave::ensureConnected() {
    if (connected_) {
        return true;
    }

    // A fresh context for every connection attempt so that no state
    // of the old connection remains
    ctx_.reset(modbus_new_tcp(host_.c_str(), port_));
    if (!ctx_) {
        lastError_ = std::format("modbus_new_tcp: {}", modbus_strerror(errno));
        return false;
    }
    modbus_set_slave(ctx_.get(), unitId_);

    // Own short response timeout instead of the operating system's TCP retransmissions (Q-Z1);
    // libmodbus also uses it for connecting
    const auto ms = responseTimeout_.count();
    modbus_set_response_timeout(ctx_.get(), static_cast<std::uint32_t>(ms / 1000),
                                static_cast<std::uint32_t>((ms % 1000) * 1000));

    // No automatic retry in libmodbus; this class controls reconnection (Q-Z2)
    modbus_set_error_recovery(ctx_.get(), MODBUS_ERROR_RECOVERY_NONE);

    if (modbus_connect(ctx_.get()) == -1) {
        lastError_ = std::format("connect: {}", modbus_strerror(errno));
        ctx_.reset();
        return false;
    }
    connected_ = true;
    return true;
}

void ModbusSlave::disconnect() {
    ctx_.reset();
    connected_ = false;
}

void ModbusSlave::recordFailure() {
    ++consecutiveFailures_;
    if (consecutiveFailures_ >= failuresUntilOffline_) {
        state_ = SlaveState::Offline;
    }
}

ReadResult ModbusSlave::readInputRegisters(int firstRegister, std::span<std::uint16_t> out) {
    if (!ensureConnected()) {
        recordFailure();
        return ReadResult::ConnectionError;
    }

    const int n = modbus_read_input_registers(ctx_.get(), firstRegister,
                                              static_cast<int>(out.size()), out.data());
    if (n == static_cast<int>(out.size())) {
        consecutiveFailures_ = 0;
        state_ = SlaveState::Online;
        return ReadResult::Ok;
    }

    const int error = errno;
    if (n == -1 && isModbusException(error)) {
        // The slave answered, so the connection is fine
        lastError_ = std::format("exception: {}", modbus_strerror(error));
        consecutiveFailures_ = 0;
        state_ = SlaveState::Online;
        return ReadResult::Exception;
    }

    // No response or connection lost: close the connection instead of retrying on it,
    // otherwise the requests pile up in the TCP buffer (Q-Z2)
    lastError_ = n == -1 ? std::string(modbus_strerror(error))
                         : std::format("short read: {} of {} registers", n, out.size());
    disconnect();
    recordFailure();
    return ReadResult::ConnectionError;
}

const char* toString(SlaveState state) {
    switch (state) {
        case SlaveState::Online:
            return "online";
        case SlaveState::Offline:
            return "offline";
    }
    return "unknown";
}

}  // namespace gateway
