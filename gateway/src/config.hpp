// Konfiguration des Gateways aus einer TOML-Datei: OPC-UA-Server mit Absicherung, Log-Ausgabe,
// Slaves und deren Registerbelegung. Slaves und Belegungen lassen sich so ohne Änderung am Code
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

// Absicherung des OPC-UA-Servers. Die Dateien liegen außerhalb des Repositorys; ein Pfad mit
// "~/" am Anfang beginnt im Home-Verzeichnis, ein relativer Pfad beim Ordner der Konfigurationsdatei.
struct SecurityConfig {
    std::filesystem::path certificate;     // Serverzertifikat (DER), mit ApplicationUri im SAN
    std::filesystem::path privateKey;      // privater Schlüssel dazu, nur für den Besitzer lesbar
    std::filesystem::path trustedClients;  // Ordner mit den Zertifikaten zugelassener Clients
    std::filesystem::path users;           // Benutzer mit Passwort (loadUsers), nur für den Besitzer lesbar
    // Zusätzlicher Endpunkt ohne Signatur und Verschlüsselung, nur für die Messung des
    // Overheads der Verschlüsselung (L-S4)
    bool allowUnencrypted = false;
};

struct OpcUaConfig {
    std::uint16_t port = 4840;
    // Untergrenze für das Sendeintervall der Abonnements; begrenzt die Latenz nach unten (L-P1)
    double minPublishingIntervalMs = 100.0;
    // Obergrenze für die Warteschlange je überwachter Variable; bestimmt, wie lange das Gateway
    // Meldungen für einen nicht abholenden Client puffert (L-Z5)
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
    bool logValues = true;  // jede gelesene Wertezeile ausgeben; für Messläufe abschaltbar
};

// Fehler in der Konfiguration; die Meldung nennt Datei, Zeile und Schlüssel
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Liest und prüft die Konfigurationsdatei; wirft ConfigError
GatewayConfig loadConfig(const std::filesystem::path& path);

// Wie loadConfig, aber aus einem Text; sourceName erscheint in den Fehlermeldungen,
// relative Pfade beginnen bei baseDir
GatewayConfig parseConfig(std::string_view text, std::string_view sourceName,
                          const std::filesystem::path& baseDir = {});

// Liest die Benutzerdatei: ein oder mehrere [[user]] mit name und password. Wirft ConfigError,
// auch wenn die Datei für Gruppe oder andere lesbar ist.
std::vector<UserLogin> loadUsers(const std::filesystem::path& path);

// Wirft ConfigError, wenn die Datei fehlt oder Gruppe bzw. andere Rechte darauf haben
// (für Passwörter und private Schlüssel)
void requireOwnerOnly(const std::filesystem::path& path, std::string_view what);

}  // namespace gateway
