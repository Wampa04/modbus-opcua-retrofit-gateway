// OPC-UA-Server, der die Messgrößen der Modbus-Slaves als Variablen bereitstellt:
// je Slave ein Objekt unter Objects, darunter je Messgröße eine Variable und ConnectionState.
// Die Abfrage-Threads schreiben nach jeder Abfrage Wert, Quell-Zeitstempel und Status in die
// Variablen (Q-F1, Q-F2, Q-Z4, L-F2). Weil jeder neue Wert geschrieben wird, bekommt ein Client
// mit Abtastintervall 0 jede Änderung ohne zyklisches Abtasten; es bleibt nur das Sendeintervall
// des Abonnements, dessen Untergrenze die Konfiguration festlegt.
// Zugang nur verschlüsselt, mit Benutzername und Passwort und nur lesend; Clients brauchen ein
// Zertifikat im Ordner der zugelassenen Clients (SecurityConfig).
#pragma once

#include "config.hpp"
#include "value_store.hpp"

#include <cstddef>
#include <cstdint>
#include <open62541/server.h>
#include <string>
#include <vector>

// update() wird aus den Abfrage-Threads parallel zum Server-Thread aufgerufen; das setzt
// ein threadsicher gebautes open62541 voraus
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

    // Läuft, bis running auf false gesetzt wird (blockiert)
    UA_StatusCode run(volatile UA_Boolean& running);

    // Schreibt den Stand eines Slaves (Index wie in der Konfiguration) in seine Variablen.
    // Liefert den ersten Fehler beim Schreiben oder UA_STATUSCODE_GOOD.
    UA_StatusCode update(std::size_t slave, const Sample& sample);

private:
    struct SlaveNodes {
        SlaveConfig config;
        std::vector<std::string> channelNodeIds;  // je Kanal, Reihenfolge wie config.channels
        std::string stateNodeId;
    };

    void addSlaveNodes(const SlaveNodes& slave);

    std::vector<SlaveNodes> slaves_;
    UA_Server* server_ = nullptr;
    UA_UInt16 namespaceIndex_ = 0;
};

}  // namespace gateway
