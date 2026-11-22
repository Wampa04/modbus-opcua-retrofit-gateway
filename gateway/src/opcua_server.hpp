// OPC-UA-Server, der die Messgrößen eines Modbus-Slaves als Variablen bereitstellt.
// Jede Variable liest beim Zugriff den aktuellen Stand aus dem ValueStore und
// liefert Wert, Quell-Zeitstempel und Status (Q-F1, Q-F2, Q-Z4, L-F2). Der Server
// greift selbst nur in seinem eigenen Thread auf open62541 zu.
#pragma once

#include "config.hpp"
#include "value_store.hpp"

#include <atomic>
#include <cstdint>
#include <open62541/server.h>
#include <vector>

namespace gateway {

class OpcUaServer {
public:
    OpcUaServer(ValueStore& store, SlaveConfig slave, std::uint16_t port);
    ~OpcUaServer();

    OpcUaServer(const OpcUaServer&) = delete;
    OpcUaServer& operator=(const OpcUaServer&) = delete;

    // Läuft, bis running auf false gesetzt wird (blockiert)
    UA_StatusCode run(volatile UA_Boolean& running);

    // Kontext je Variable: woher der Datenquellen-Callback seinen Wert nimmt
    struct NodeContext {
        const ValueStore* store;
        const Channel* channel;       // nullptr: Variable ConnectionState
        const std::atomic<bool>* serving;  // false, solange die Knoten noch angelegt werden
    };

private:
    void addSlaveNodes();

    ValueStore& store_;
    // Eigene Kopie, damit die Zeiger in contexts_ so lange gültig bleiben wie der Server
    const SlaveConfig slave_;
    UA_Server* server_ = nullptr;
    UA_UInt16 namespaceIndex_ = 0;
    std::vector<NodeContext> contexts_;
    std::atomic<bool> serving_{false};
};

}  // namespace gateway
