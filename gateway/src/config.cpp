#include "config.hpp"

#include <toml++/toml.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <initializer_list>
#include <set>
#include <sstream>
#include <utility>

namespace gateway {

namespace {

// Höchstzahl an Input Registern in einer Anfrage mit Funktionscode 04
constexpr std::int64_t kMaxRegistersPerRequest = 125;

// Liest eine Tabelle der Datei und erzeugt Fehlermeldungen mit Zeile und Schlüsselpfad
class TableReader {
public:
    TableReader(const toml::table& table, std::string path, std::string_view source)
        : table_(table), path_(std::move(path)), source_(source) {}

    // Reader für eine untergeordnete Tabelle, z. B. slave[0].channel[2]
    [[nodiscard]] TableReader child(const toml::table& table, std::string_view name) const {
        return TableReader{table, pathOf(name), source_};
    }

    [[noreturn]] void fail(const toml::node& node, std::string_view key,
                           std::string_view message) const {
        throw ConfigError(std::format("{}:{}: {}: {}", source_, node.source().begin.line,
                                      pathOf(key), message));
    }

    [[nodiscard]] std::string pathOf(std::string_view key) const {
        return path_.empty() ? std::string{key} : std::format("{}.{}", path_, key);
    }

    // Unbekannte Schlüssel (etwa Tippfehler) sind ein Fehler, statt still übergangen zu werden
    void rejectUnknownKeys(std::initializer_list<std::string_view> known) const {
        for (auto&& [key, value] : table_) {
            if (std::ranges::find(known, key.str()) == known.end()) {
                fail(value, key.str(), "unknown key");
            }
        }
    }

    [[nodiscard]] const toml::node& require(std::string_view key) const {
        const toml::node* node = table_.get(key);
        if (node == nullptr) {
            fail(table_, key, "missing");
        }
        return *node;
    }

    [[nodiscard]] std::int64_t integer(std::string_view key, std::int64_t min, std::int64_t max) const {
        const toml::node& node = require(key);
        if (!node.is_integer()) {
            fail(node, key, "must be an integer");
        }
        const std::int64_t value = node.as_integer()->get();
        if (value < min || value > max) {
            fail(node, key, std::format("must be between {} and {}, is {}", min, max, value));
        }
        return value;
    }

    // Ganzzahl oder Gleitkommazahl, z. B. scale = 1 oder scale = 0.01
    [[nodiscard]] double number(std::string_view key) const {
        const toml::node& node = require(key);
        if (node.is_integer()) {
            return static_cast<double>(node.as_integer()->get());
        }
        if (node.is_floating_point()) {
            return node.as_floating_point()->get();
        }
        fail(node, key, "must be a number");
    }

    [[nodiscard]] std::string string(std::string_view key) const {
        const toml::node& node = require(key);
        if (!node.is_string()) {
            fail(node, key, "must be a string");
        }
        return node.as_string()->get();
    }

    // Name für den OPC-UA-Adressraum: nicht leer, nur Buchstaben, Ziffern, '_' und '-',
    // weil die NodeIds aus den Namen mit '.' zusammengesetzt werden
    [[nodiscard]] std::string name(std::string_view key) const {
        std::string value = string(key);
        const bool valid = !value.empty() && std::ranges::all_of(value, [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-';
        });
        if (!valid) {
            fail(require(key), key,
                 std::format("'{}' must be non-empty and contain only letters, digits, '_' or '-'",
                             value));
        }
        return value;
    }

    [[nodiscard]] bool boolean(std::string_view key) const {
        const toml::node& node = require(key);
        if (!node.is_boolean()) {
            fail(node, key, "must be true or false");
        }
        return node.as_boolean()->get();
    }

    // Ein Array aus Tabellen ([[key]]) mit mindestens einem Eintrag
    [[nodiscard]] const toml::array& tables(std::string_view key) const {
        const toml::node& node = require(key);
        const toml::array* array = node.as_array();
        if (array == nullptr || array->empty() || !array->is_array_of_tables()) {
            fail(node, key, std::format("must be one or more [[{}]] tables", pathOf(key)));
        }
        return *array;
    }

    // Eine Tabelle ([key])
    [[nodiscard]] const toml::table& table(std::string_view key) const {
        const toml::node& node = require(key);
        if (!node.is_table()) {
            fail(node, key, std::format("must be a [{}] table", pathOf(key)));
        }
        return *node.as_table();
    }

private:
    const toml::table& table_;
    std::string path_;
    std::string_view source_;
};

RegisterType parseType(const TableReader& reader) {
    const std::string type = reader.string("type");
    if (type == "uint16") {
        return RegisterType::UInt16;
    }
    if (type == "int16") {
        return RegisterType::Int16;
    }
    if (type == "uint32_be") {
        return RegisterType::UInt32Be;
    }
    reader.fail(reader.require("type"), "type",
                std::format("'{}' is not one of uint16, int16, uint32_be", type));
}

Channel parseChannel(const TableReader& reader, int registerCount) {
    reader.rejectUnknownKeys(
        {"name", "unit", "offset", "type", "scale", "decimals", "no_value_marker"});

    Channel channel;
    channel.name = reader.name("name");
    channel.unit = reader.string("unit");
    channel.type = parseType(reader);
    // Der Kanal muss ganz im gelesenen Block liegen
    const int lastOffset = registerCount - registerWidth(channel.type);
    if (lastOffset < 0) {
        reader.fail(reader.require("type"), "type",
                    std::format("needs {} registers, the block has only {}",
                                registerWidth(channel.type), registerCount));
    }
    channel.offset = static_cast<int>(reader.integer("offset", 0, lastOffset));
    channel.scale = reader.number("scale");
    if (!std::isfinite(channel.scale) || channel.scale == 0.0) {
        reader.fail(reader.require("scale"), "scale", "must be a finite number other than 0");
    }
    channel.decimals = static_cast<int>(reader.integer("decimals", 0, 9));
    channel.noValueMarker = reader.boolean("no_value_marker");
    return channel;
}

SlaveConfig parseSlave(const TableReader& reader) {
    reader.rejectUnknownKeys({"name", "host", "port", "unit_id", "poll_interval_ms",
                              "response_timeout_ms", "failures_until_offline", "first_register",
                              "register_count", "channel"});

    SlaveConfig slave;
    slave.name = reader.name("name");
    slave.host = reader.string("host");
    if (slave.host.empty()) {
        reader.fail(reader.require("host"), "host", "must not be empty");
    }
    slave.port = static_cast<int>(reader.integer("port", 1, 65535));
    slave.unitId = static_cast<int>(reader.integer("unit_id", 0, 247));
    slave.pollInterval =
        std::chrono::milliseconds{reader.integer("poll_interval_ms", 2, 3'600'000)};
    // Die Zeitüberschreitung muss kürzer als der Takt sein, sonst fällt ein Ausfall
    // nicht im selben Zyklus auf (Q-Z1)
    slave.responseTimeout = std::chrono::milliseconds{
        reader.integer("response_timeout_ms", 1, slave.pollInterval.count() - 1)};
    slave.failuresUntilOffline =
        static_cast<int>(reader.integer("failures_until_offline", 1, 100));
    slave.firstRegister = static_cast<int>(reader.integer("first_register", 0, 65535));
    slave.registerCount = static_cast<int>(reader.integer(
        "register_count", 1,
        std::min(kMaxRegistersPerRequest, std::int64_t{65536} - slave.firstRegister)));

    const toml::array& channels = reader.tables("channel");
    std::set<std::string> names;
    for (std::size_t i = 0; i < channels.size(); ++i) {
        const TableReader channelReader =
            reader.child(*channels.get(i)->as_table(), std::format("channel[{}]", i));
        Channel channel = parseChannel(channelReader, slave.registerCount);
        if (!names.insert(channel.name).second) {
            channelReader.fail(channelReader.require("name"), "name",
                               std::format("'{}' is used twice in this slave", channel.name));
        }
        slave.channels.push_back(std::move(channel));
    }
    return slave;
}

// Pfad aus der Datei: "~/" am Anfang steht für das Home-Verzeichnis, ein relativer Pfad
// beginnt beim Ordner der Konfigurationsdatei
std::filesystem::path resolvePath(const TableReader& reader, std::string_view key,
                                  const std::filesystem::path& baseDir) {
    const std::string value = reader.string(key);
    if (value.empty()) {
        reader.fail(reader.require(key), key, "must not be empty");
    }
    if (value.starts_with("~/")) {
        const char* home = std::getenv("HOME");
        if (home == nullptr || *home == '\0') {
            reader.fail(reader.require(key), key, "starts with ~/ but HOME is not set");
        }
        return std::filesystem::path{home} / value.substr(2);
    }
    const std::filesystem::path path{value};
    return path.is_absolute() ? path : baseDir / path;
}

SecurityConfig parseSecurity(const TableReader& reader, const std::filesystem::path& baseDir) {
    reader.rejectUnknownKeys(
        {"certificate", "private_key", "trusted_clients", "users", "allow_unencrypted"});

    SecurityConfig security;
    security.certificate = resolvePath(reader, "certificate", baseDir);
    security.privateKey = resolvePath(reader, "private_key", baseDir);
    security.trustedClients = resolvePath(reader, "trusted_clients", baseDir);
    security.users = resolvePath(reader, "users", baseDir);
    security.allowUnencrypted = reader.boolean("allow_unencrypted");
    return security;
}

toml::table parseToml(std::string_view text, std::string_view sourceName) {
    try {
        return toml::parse(text, sourceName);
    } catch (const toml::parse_error& e) {
        throw ConfigError(
            std::format("{}:{}: {}", sourceName, e.source().begin.line, e.description()));
    }
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file{path, std::ios::binary};
    if (!file) {
        throw ConfigError(std::format("{}: cannot open file", path.string()));
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

}  // namespace

GatewayConfig parseConfig(std::string_view text, std::string_view sourceName,
                          const std::filesystem::path& baseDir) {
    const toml::table root = parseToml(text, sourceName);

    const TableReader reader{root, "", sourceName};
    reader.rejectUnknownKeys({"opcua", "log", "slave"});

    GatewayConfig config;
    const TableReader opcua = reader.child(reader.table("opcua"), "opcua");
    opcua.rejectUnknownKeys({"port", "min_publishing_interval_ms", "max_queue_size", "security"});
    config.opcua.port = static_cast<std::uint16_t>(opcua.integer("port", 1, 65535));
    config.opcua.minPublishingIntervalMs = opcua.number("min_publishing_interval_ms");
    if (!(config.opcua.minPublishingIntervalMs >= 1.0 &&
          config.opcua.minPublishingIntervalMs <= 60'000.0)) {
        opcua.fail(opcua.require("min_publishing_interval_ms"), "min_publishing_interval_ms",
                   "must be between 1 and 60000");
    }
    config.opcua.maxQueueSize =
        static_cast<std::uint32_t>(opcua.integer("max_queue_size", 1, 100'000));
    config.opcua.security =
        parseSecurity(opcua.child(opcua.table("security"), "security"), baseDir);

    const TableReader log = reader.child(reader.table("log"), "log");
    log.rejectUnknownKeys({"values"});
    config.logValues = log.boolean("values");

    const toml::array& slaves = reader.tables("slave");
    std::set<std::string> names;
    for (std::size_t i = 0; i < slaves.size(); ++i) {
        const TableReader slaveReader =
            reader.child(*slaves.get(i)->as_table(), std::format("slave[{}]", i));
        SlaveConfig slave = parseSlave(slaveReader);
        if (!names.insert(slave.name).second) {
            slaveReader.fail(slaveReader.require("name"), "name",
                             std::format("'{}' is used twice", slave.name));
        }
        config.slaves.push_back(std::move(slave));
    }
    return config;
}

GatewayConfig loadConfig(const std::filesystem::path& path) {
    return parseConfig(readFile(path), path.string(), path.parent_path());
}

void requireOwnerOnly(const std::filesystem::path& path, std::string_view what) {
    std::error_code error;
    const std::filesystem::file_status status = std::filesystem::status(path, error);
    if (error || !std::filesystem::is_regular_file(status)) {
        throw ConfigError(std::format("{}: {} not found", path.string(), what));
    }
    using std::filesystem::perms;
    if ((status.permissions() & (perms::group_all | perms::others_all)) != perms::none) {
        throw ConfigError(std::format(
            "{}: {} must be accessible by its owner only (chmod 600)", path.string(), what));
    }
}

std::vector<UserLogin> loadUsers(const std::filesystem::path& path) {
    requireOwnerOnly(path, "users file");
    const std::string source = path.string();
    const toml::table root = parseToml(readFile(path), source);

    const TableReader reader{root, "", source};
    reader.rejectUnknownKeys({"user"});
    const toml::array& users = reader.tables("user");

    std::vector<UserLogin> logins;
    std::set<std::string> names;
    for (std::size_t i = 0; i < users.size(); ++i) {
        const TableReader userReader =
            reader.child(*users.get(i)->as_table(), std::format("user[{}]", i));
        userReader.rejectUnknownKeys({"name", "password"});
        UserLogin login{userReader.string("name"), userReader.string("password")};
        if (login.name.empty()) {
            userReader.fail(userReader.require("name"), "name", "must not be empty");
        }
        if (login.password.empty()) {
            userReader.fail(userReader.require("password"), "password", "must not be empty");
        }
        if (!names.insert(login.name).second) {
            userReader.fail(userReader.require("name"), "name",
                            std::format("'{}' is used twice", login.name));
        }
        logins.push_back(std::move(login));
    }
    return logins;
}

}  // namespace gateway
