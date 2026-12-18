// OPC UA server that exposes the measured quantities of the Modbus slaves as variables:
// one object per slave under Objects, below it one variable per quantity and ConnectionState.
// After every poll the polling threads write value, source timestamp and status into the
// variables (Q-F1, Q-F2, Q-Z4, L-F2). Because every new value is written, a client with
// sampling interval 0 gets every change without cyclic sampling; only the publishing interval
// of the subscription remains, whose lower bound is set by the configuration.
// Access only encrypted, with user name and password, and read-only; clients need a
// certificate in the folder of trusted clients (SecurityConfig).
#pragma once

#include "config.hpp"
#include "value_store.hpp"

#include <cstddef>
#include <cstdint>
#include <open62541/server.h>
#include <string>
#include <vector>

// update() is called from the polling threads in parallel with the server thread; this
// requires open62541 to be built thread-safe
#if UA_MULTITHREADING < 100
#error "open62541 must be built with UA_MULTITHREADING >= 100"
#endif

namespace gateway {

class OpcUaServer {
public:
    OpcUaServer(std::vector<SlaveConfig> slaves, const OpcUaConfig& config);
    ~OpcUaServer();

    OpcUaServer(const OpcUaServer&) = delete;
    OpcUaServer& operator=(const OpcUaServer&) = delete;

    // Runs until running is set to false (blocking)
    UA_StatusCode run(volatile UA_Boolean& running);

    // Writes the state of a slave (index as in the configuration) into its variables.
    // Returns the first write error or UA_STATUSCODE_GOOD.
    UA_StatusCode update(std::size_t slave, const Sample& sample);

private:
    struct SlaveNodes {
        SlaveConfig config;
        std::vector<std::string> channelNodeIds;  // per channel, same order as config.channels
        std::string stateNodeId;
    };

    void addSlaveNodes(const SlaveNodes& slave);

    std::vector<SlaveNodes> slaves_;
    UA_Server* server_ = nullptr;
    UA_UInt16 namespaceIndex_ = 0;
};

}  // namespace gateway
