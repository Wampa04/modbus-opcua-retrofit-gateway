// Verbindung zu einem Modbus-TCP-Slave mit eigener Zeitüberschreitung,
// Ausfallerkennung und selbstständigem Neuaufbau (Q-Z1 bis Q-Z3, L-Z5).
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
        ConnectionError,  // keine Antwort oder Verbindung verloren
        Exception,        // Slave antwortet mit Exception-Code
    };

    enum class SlaveState {
        Online,
        Offline,  // mehrere Abfragen in Folge ohne Antwort
    };

    class ModbusSlave {
    public:
        ModbusSlave(std::string host, int port, int unitId, std::chrono::milliseconds responseTimeout,
                    int failuresUntilOffline);
        ~ModbusSlave();

        ModbusSlave(const ModbusSlave&) = delete;
        ModbusSlave& operator=(const ModbusSlave&) = delete;

        // Liest Input Register in einer Anfrage (FC 04). Baut die Verbindung bei Bedarf
        // vorher auf; nach einem Verbindungsfehler wird sie geschlossen, nicht wiederverwendet.
        ReadResult readInputRegisters(int firstRegister, std::span<std::uint16_t> out);

        SlaveState state() const { return state_; }
        int consecutiveFailures() const { return consecutiveFailures_; }
        // Text zum letzten Fehler (libmodbus bzw. Exception-Code)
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