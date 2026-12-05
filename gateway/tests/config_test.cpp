// Prüft das Einlesen der Konfiguration: die mitgelieferten Dateien in config/
// (gateway.toml und die Messkonfigurationen scale_*.toml), typische Fehler, die mit Zeile
// und Schlüssel gemeldet werden müssen, und die Benutzerdatei der Absicherung.
// Ohne Test-Framework: jeder Fehlschlag wird ausgegeben, der Exit-Code zählt.

#include "config.hpp"

#include <array>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool ok, std::string_view what) {
    if (!ok) {
        ++g_failures;
        std::println(stderr, "FAIL {}", what);
    }
}

// Gültiger Kern für die Fehlerfälle: ein Slave mit einem Kanal
constexpr std::string_view kValid = R"(
[opcua]
port = 4840
min_publishing_interval_ms = 5
max_queue_size = 600

[log]
values = false

[[slave]]
name = "S1"
host = "127.0.0.1"
port = 502
unit_id = 1
poll_interval_ms = 1000
response_timeout_ms = 500
failures_until_offline = 3
first_register = 0
register_count = 2

  [[slave.channel]]
  name = "runtime"
  unit = "s"
  offset = 0
  type = "uint32_be"
  scale = 1
  decimals = 0
  no_value_marker = false

[opcua.security]
certificate = "pki/cert.der"
private_key = "/etc/gateway/key.der"
trusted_clients = "~/trusted"
users = "users.toml"
allow_unencrypted = false
)";

std::string replaced(std::string_view from, std::string_view to) {
    std::string text{kValid};
    const auto pos = text.find(from);
    if (pos == std::string::npos) {
        std::println(stderr, "test setup: '{}' not found", from);
        std::abort();
    }
    text.replace(pos, from.size(), to);
    return text;
}

// Erwartet einen ConfigError, dessen Meldung expected enthält
void expectError(std::string_view what, const std::string& text, std::string_view expected) {
    try {
        gateway::parseConfig(text, "test.toml");
        ++g_failures;
        std::println(stderr, "FAIL {}: no error", what);
    } catch (const gateway::ConfigError& e) {
        const std::string message = e.what();
        if (message.find(expected) == std::string::npos) {
            ++g_failures;
            std::println(stderr, "FAIL {}: expected '{}' in '{}'", what, expected, message);
        }
    }
}

void testShippedConfig() {
    const auto config = gateway::loadConfig(GATEWAY_DEFAULT_CONFIG);
    check(config.opcua.port == 4840 && config.opcua.minPublishingIntervalMs == 5.0 &&
              config.opcua.maxQueueSize == 600,
          "shipped: opcua port, minimum publishing interval and maximum queue size");
    const std::filesystem::path pki = std::filesystem::path{std::getenv("HOME")} / "gateway-pki";
    const auto& sec = config.opcua.security;
    check(sec.certificate == pki / "own/server_cert.der" && sec.privateKey == pki / "own/server_key.der" &&
              sec.trustedClients == pki / "trusted" && sec.users == pki / "users.toml",
          "shipped: security files under ~/gateway-pki");
    check(!sec.allowUnencrypted, "shipped: no endpoint without security");
    check(config.slaves.size() == 1, "shipped: one slave");
    if (config.slaves.size() != 1) {
        return;
    }
    const auto& s = config.slaves.front();
    check(s.name == "ModbusSlave", "shipped: slave name");
    check(s.host == "192.168.0.120" && s.port == 502 && s.unitId == 1, "shipped: address");
    check(s.pollInterval.count() == 1000 && s.responseTimeout.count() == 500,
          "shipped: poll interval and timeout");
    check(s.failuresUntilOffline == 3, "shipped: failures until offline");
    check(s.firstRegister == 0 && s.registerCount == 8, "shipped: register block");
    check(s.channels.size() == 7, "shipped: seven channels");
    if (s.channels.size() != 7) {
        return;
    }
    const auto& t = s.channels[2];
    check(t.name == "temperature" && t.unit == "°C" && t.offset == 3 &&
              t.type == gateway::RegisterType::Int16 && t.scale == 0.01 && t.decimals == 2 &&
              t.noValueMarker,
          "shipped: temperature channel");
    const auto& r = s.channels[1];
    check(r.name == "runtime" && r.type == gateway::RegisterType::UInt32Be && r.offset == 1 &&
              !r.noValueMarker,
          "shipped: runtime channel");
}

// Messkonfigurationen: realer Slave zuerst, dann Sim01, Sim02, ... auf aufsteigenden Ports;
// alle mit dem Abfragetakt der Messreihen (100 ms, Zeitüberschreitung 50 ms)
void testScaleConfigs() {
    const std::filesystem::path dir = std::filesystem::path{GATEWAY_DEFAULT_CONFIG}.parent_path();
    const auto shipped = gateway::loadConfig(GATEWAY_DEFAULT_CONFIG);
    for (const std::size_t size : std::array<std::size_t, 4>{1, 5, 10, 20}) {
        const auto path = dir / std::format("scale_{:02d}.toml", size);
        const std::string label = path.filename().string();
        try {
            const auto config = gateway::loadConfig(path);
            check(config.slaves.size() == size, std::format("{}: {} slaves", label, size));
            if (config.slaves.size() != size) {
                continue;
            }
            check(config.slaves.front().name == "ModbusSlave", label + ": real slave first");
            check(!config.logValues, label + ": value lines off");
            check(config.opcua.maxQueueSize == shipped.opcua.maxQueueSize,
                  label + ": same maximum queue size as gateway.toml");
            const auto& sec = config.opcua.security;
            const auto& shippedSec = shipped.opcua.security;
            check(sec.certificate == shippedSec.certificate && sec.privateKey == shippedSec.privateKey &&
                      sec.trustedClients == shippedSec.trustedClients && sec.users == shippedSec.users &&
                      !sec.allowUnencrypted,
                  label + ": same security as gateway.toml, no endpoint without security");
            for (const auto& s : config.slaves) {
                check(s.pollInterval.count() == 100 && s.responseTimeout.count() == 50,
                      std::format("{}: {} polls every 100 ms with 50 ms timeout", label, s.name));
            }
            for (std::size_t i = 1; i < size; ++i) {
                const auto& s = config.slaves[i];
                check(s.name == std::format("Sim{:02d}", i) && s.host == "192.168.0.100" &&
                          s.port == static_cast<int>(5019 + i),
                      std::format("{}: slave {} name and address", label, i));
                check(s.channels.size() == shipped.slaves.front().channels.size(),
                      std::format("{}: slave {} same register map", label, i));
            }
        } catch (const std::exception& e) {
            ++g_failures;
            std::println(stderr, "FAIL {}: {}", label, e.what());
        }
    }
}

// Zweiter Slave für den gültigen Kern, Name als Platzhalter
std::string secondSlave(std::string_view name) {
    const auto begin = kValid.find("[[slave]]");
    std::string text{kValid.substr(begin, kValid.find("\n[opcua.security]") - begin)};
    text.replace(text.find("\"S1\""), 4, std::format("\"{}\"", name));
    return text;
}

// Pfade in [opcua.security]: relativ zum Ordner der Datei, absolut unverändert, ~/ im Home
void testSecurityPaths() {
    const auto config = gateway::parseConfig(kValid, "test.toml", "/base/config");
    const auto& sec = config.opcua.security;
    check(sec.certificate == "/base/config/pki/cert.der", "security: relative path");
    check(sec.privateKey == "/etc/gateway/key.der", "security: absolute path");
    check(sec.trustedClients == std::filesystem::path{std::getenv("HOME")} / "trusted",
          "security: path in home directory");
    check(sec.users == "/base/config/users.toml", "security: users file");
    check(!sec.allowUnencrypted, "security: allow_unencrypted");
}

// Schreibt eine Datei mit den angegebenen Rechten in den Testordner
std::filesystem::path writeFile(const std::filesystem::path& dir, std::string_view name,
                                std::string_view text, std::filesystem::perms perms) {
    const auto path = dir / name;
    std::ofstream{path, std::ios::binary | std::ios::trunc} << text;
    std::filesystem::permissions(path, perms);
    return path;
}

void expectUsersError(std::string_view what, const std::filesystem::path& path,
                      std::string_view expected) {
    try {
        gateway::loadUsers(path);
        ++g_failures;
        std::println(stderr, "FAIL {}: no error", what);
    } catch (const gateway::ConfigError& e) {
        const std::string message = e.what();
        if (message.find(expected) == std::string::npos) {
            ++g_failures;
            std::println(stderr, "FAIL {}: expected '{}' in '{}'", what, expected, message);
        }
    }
}

void testUsers() {
    using std::filesystem::perms;
    const auto dir = std::filesystem::temp_directory_path() / "gateway_config_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const perms ownerOnly = perms::owner_read | perms::owner_write;

    const auto good = writeFile(dir, "users.toml", R"(
[[user]]
name = "reader"
password = "secret"

[[user]]
name = "second"
password = "other"
)", ownerOnly);
    try {
        const auto users = gateway::loadUsers(good);
        check(users.size() == 2 && users[0].name == "reader" && users[0].password == "secret" &&
                  users[1].name == "second",
              "users: two users");
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL users: {}", e.what());
    }

    std::filesystem::permissions(good, ownerOnly | perms::group_read | perms::others_read);
    expectUsersError("users readable by others", good, "must be accessible by its owner only");
    expectUsersError("users missing", dir / "missing.toml", "users file not found");
    expectUsersError("users empty password",
                     writeFile(dir, "empty.toml", "[[user]]\nname = \"reader\"\npassword = \"\"\n",
                               ownerOnly),
                     "empty.toml:3: user[0].password: must not be empty");
    expectUsersError("users duplicate",
                     writeFile(dir, "dup.toml",
                               "[[user]]\nname = \"a\"\npassword = \"x\"\n"
                               "[[user]]\nname = \"a\"\npassword = \"y\"\n",
                               ownerOnly),
                     "user[1].name: 'a' is used twice");
    expectUsersError("users unknown key",
                     writeFile(dir, "role.toml",
                               "[[user]]\nname = \"a\"\npassword = \"x\"\nrole = \"admin\"\n",
                               ownerOnly),
                     "user[0].role: unknown key");
    expectUsersError("users none", writeFile(dir, "none.toml", "", ownerOnly), "user: missing");

    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
    try {
        testShippedConfig();
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL shipped config: {}", e.what());
    }

    try {
        testScaleConfigs();
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL scale configs: {}", e.what());
    }

    // Zwei Slaves in einer Datei
    try {
        const auto config =
            gateway::parseConfig(std::string{kValid} + secondSlave("S2"), "test.toml");
        check(config.slaves.size() == 2 && config.slaves[1].name == "S2", "two slaves");
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL two slaves: {}", e.what());
    }
    expectError("duplicate slave", std::string{kValid} + secondSlave("S1"),
                "slave[1].name: 'S1' is used twice");

    // Der gültige Kern selbst
    try {
        const auto config = gateway::parseConfig(kValid, "test.toml");
        check(config.slaves.front().channels.front().type == gateway::RegisterType::UInt32Be,
              "valid core");
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL valid core: {}", e.what());
    }

    try {
        testSecurityPaths();
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL security paths: {}", e.what());
    }
    try {
        testUsers();
    } catch (const std::exception& e) {
        ++g_failures;
        std::println(stderr, "FAIL users: {}", e.what());
    }

    expectError("syntax", replaced("port = 4840", "port = "), "test.toml:3");
    expectError("missing security", std::string{kValid.substr(0, kValid.find("\n[opcua.security]"))},
                "opcua.security: missing");
    expectError("unknown security key", replaced("allow_unencrypted", "allow_plaintext"),
                "opcua.security.allow_plaintext: unknown key");
    expectError("empty path", replaced("\"users.toml\"", "\"\""),
                "opcua.security.users: must not be empty");
    expectError("unencrypted not bool", replaced("allow_unencrypted = false", "allow_unencrypted = 1"),
                "opcua.security.allow_unencrypted: must be true or false");
    expectError("publishing interval too small",
                replaced("min_publishing_interval_ms = 5", "min_publishing_interval_ms = 0.5"),
                "opcua.min_publishing_interval_ms: must be between 1 and 60000");
    expectError("queue size", replaced("max_queue_size = 600", "max_queue_size = 0"),
                "opcua.max_queue_size: must be between 1 and 100000");
    expectError("missing log table", replaced("[log]\nvalues = false\n", ""), "log: missing");
    expectError("log not bool", replaced("values = false", "values = 0"),
                "log.values: must be true or false");
    expectError("missing key", replaced("unit_id = 1\n", ""), "test.toml:10: slave[0].unit_id: missing");
    expectError("unknown key", replaced("poll_interval_ms", "poll_intervall_ms"),
                "slave[0].poll_intervall_ms: unknown key");
    expectError("wrong type", replaced("port = 502", "port = \"502\""),
                "slave[0].port: must be an integer");
    expectError("timeout not below interval", replaced("response_timeout_ms = 500", "response_timeout_ms = 1000"),
                "slave[0].response_timeout_ms: must be between 1 and 999");
    expectError("too many registers", replaced("register_count = 2", "register_count = 126"),
                "slave[0].register_count: must be between 1 and 125");
    expectError("channel outside block", replaced("offset = 0", "offset = 1"),
                "slave[0].channel[0].offset: must be between 0 and 0");
    expectError("unknown type", replaced("\"uint32_be\"", "\"float32\""),
                "slave[0].channel[0].type: 'float32' is not one of");
    expectError("bad name", replaced("name = \"runtime\"", "name = \"run.time\""),
                "slave[0].channel[0].name: 'run.time' must be non-empty");
    expectError("scale zero", replaced("scale = 1", "scale = 0"),
                "slave[0].channel[0].scale: must be a finite number other than 0");
    expectError("no channel", replaced("  [[slave.channel]]", "  [slave.unused]"),
                "slave[0].unused: unknown key");
    expectError("no slave", std::string{kValid.substr(0, kValid.find("[[slave]]"))} +
                                std::string{kValid.substr(kValid.find("[opcua.security]"))},
                "slave: missing");
    expectError("empty file", "", "test.toml:1: opcua: missing");
    expectError("duplicate channel",
                std::string{kValid} + R"(
  [[slave.channel]]
  name = "runtime"
  unit = ""
  offset = 0
  type = "uint16"
  scale = 1
  decimals = 0
  no_value_marker = false
)",
                "slave[0].channel[1].name: 'runtime' is used twice");

    try {
        gateway::loadConfig("does-not-exist.toml");
        ++g_failures;
        std::println(stderr, "FAIL missing file: no error");
    } catch (const gateway::ConfigError& e) {
        check(std::string{e.what()}.find("cannot open file") != std::string::npos,
              "missing file message");
    }

    if (g_failures == 0) {
        std::println("all config tests passed");
    }
    return g_failures == 0 ? 0 : 1;
}
