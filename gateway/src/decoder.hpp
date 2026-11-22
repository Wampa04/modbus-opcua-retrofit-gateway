// Umrechnung der Modbus-Rohwerte in Messgrößen mit Bedeutung
// (Q-F1: Typ, Vorzeichen, Einheit, Wortreihenfolge; Q-F2: 0x8000 = kein Wert).
// Die Registerbelegung selbst steht in der Konfigurationsdatei (config.hpp).
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace gateway {

// Wie ein Wert in den Registern abgelegt ist
enum class RegisterType {
    UInt16,    // ein Register, ohne Vorzeichen
    Int16,     // ein Register, Zweierkomplement
    UInt32Be,  // zwei Register, oberes Wort zuerst (Big Endian)
};

// Anzahl der Register, die ein Wert dieses Typs belegt
constexpr int registerWidth(RegisterType type) {
    return type == RegisterType::UInt32Be ? 2 : 1;
}

// Beschreibung einer Messgröße in der Registerbelegung
struct Channel {
    std::string name;
    std::string unit;
    int offset = 0;                          // Index des (ersten) Registers im gelesenen Block
    RegisterType type = RegisterType::UInt16;
    double scale = 1.0;                      // physikalischer Wert = Rohwert * scale
    int decimals = 0;                        // Nachkommastellen, auf die gerundet wird
    bool noValueMarker = false;              // true: 0x8000 bedeutet „Sensor liefert keinen Wert“
};

inline constexpr std::uint16_t kNoValue = 0x8000;

// Rechnet eine Messgröße aus dem gelesenen Registerblock um.
// Liefert std::nullopt, wenn der Sensor keinen Wert hat (0x8000)
// oder der Block zu kurz für den Kanal ist.
std::optional<double> decode(const Channel& channel, std::span<const std::uint16_t> regs);

}  // namespace gateway
