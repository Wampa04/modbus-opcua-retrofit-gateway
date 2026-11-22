// Konfiguration des Gateways aus einer TOML-Datei: OPC-UA-Port, Slaves und deren
// Registerbelegung. Slaves und Belegungen lassen sich so ohne Änderung am Code
// hinzufügen oder tauschen (L-K2), Abfragetakt je Slave einstellbar (Q-P2).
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
    std::string name;  // erscheint als Objekt im OPC-UA-Adressraum
    std::string host;
    int port = 502;
    int unitId = 1;
    std::chrono::milliseconds pollInterval{1000};
    std::chrono::milliseconds responseTimeout{500};
    int failuresUntilOffline = 3;
    int firstRegister = 0;   // erstes Input Register des Blocks
    int registerCount = 0;   // Länge des Blocks, in einer Anfrage gelesen (Q-P1)
    std::vector<Channel> channels;
};

struct GatewayConfig {
    std::uint16_t opcUaPort = 4840;
    std::vector<SlaveConfig> slaves;
};

// Fehler in der Konfiguration; die Meldung nennt Datei, Zeile und Schlüssel
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Liest und prüft die Konfigurationsdatei; wirft ConfigError
GatewayConfig loadConfig(const std::filesystem::path& path);

// Wie loadConfig, aber aus einem Text; sourceName erscheint in den Fehlermeldungen
GatewayConfig parseConfig(std::string_view text, std::string_view sourceName);

}  // namespace gateway
