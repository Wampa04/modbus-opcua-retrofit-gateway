// Schritt 2: Prüft nur, ob Build-Umgebung und Bibliotheken funktionieren.
// Gibt die Versionen von Compiler-Standard, libmodbus und open62541 aus.

#include <modbus.h>
#include <open62541/server.h>

#include <print>

int main() {
    std::println("retrofit-gateway: build check");
    std::println("C++ standard: {}", __cplusplus);

    // Version, gegen die kompiliert wurde, und Version der geladenen Bibliothek
    std::println("libmodbus: compiled {}, runtime {}.{}.{}",
                 LIBMODBUS_VERSION_STRING,
                 libmodbus_version_major,
                 libmodbus_version_minor,
                 libmodbus_version_micro);

    std::println("open62541: {}.{}.{}",
                 UA_OPEN62541_VER_MAJOR,
                 UA_OPEN62541_VER_MINOR,
                 UA_OPEN62541_VER_PATCH);

#ifdef UA_ENABLE_ENCRYPTION
    std::println("open62541 encryption: enabled");
#else
    std::println("open62541 encryption: disabled");
#endif

    // Einmal einen Server anlegen und wieder freigeben, damit die Bibliothek
    // tatsächlich gelinkt und geladen wird
    UA_Server* server = UA_Server_new();
    if (server == nullptr) {
        std::println(stderr, "error: UA_Server_new failed");
        return 1;
    }
    UA_Server_delete(server);

    std::println("ok");
    return 0;
}