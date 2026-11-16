// Umrechnung der Modbus-Rohwerte in Messgrößen mit Bedeutung
// (Q-F1: Typ, Vorzeichen, Einheit, Wortreihenfolge; Q-F2: 0x8000 = kein Wert).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace gateway {

    // Wie ein Wert in den Registern abgelegt ist
    enum class RegisterType {
        UInt16,    // ein Register, ohne Vorzeichen
        Int16,     // ein Register, Zweierkomplement
        UInt32Be,  // zwei Register, oberes Wort zuerst (Big Endian)
    };

    // Beschreibung einer Messgröße in der Registerbelegung
    struct Channel {
        std::string_view name;
        std::string_view unit;
        int offset;          // Index des (ersten) Registers im gelesenen Block
        RegisterType type;
        double scale;        // physikalischer Wert = Rohwert * scale
        int decimals;        // Nachkommastellen für die Ausgabe
        bool noValueMarker;  // true: 0x8000 bedeutet „Sensor liefert keinen Wert“
    };

    // Registerbelegung des Modbus-Slaves (05_Hardware_und_Messaufbau.md, Stand 17. Oktober 2026)
    inline constexpr int kRegisterCount = 8;
    inline constexpr std::array<Channel, 7> kChannels{{
        {"counter", "", 0, RegisterType::UInt16, 1.0, 0, false},
        {"runtime", "s", 1, RegisterType::UInt32Be, 1.0, 0, false},
        {"temperature", "°C", 3, RegisterType::Int16, 0.01, 2, true},
        {"accel_x", "mg", 4, RegisterType::Int16, 1.0, 0, true},
        {"accel_y", "mg", 5, RegisterType::Int16, 1.0, 0, true},
        {"accel_z", "mg", 6, RegisterType::Int16, 1.0, 0, true},
        {"vibration", "mg", 7, RegisterType::UInt16, 1.0, 0, true},
    }};

    inline constexpr std::uint16_t kNoValue = 0x8000;

    // Rechnet eine Messgröße aus dem gelesenen Registerblock um.
    // Liefert std::nullopt, wenn der Sensor keinen Wert hat (0x8000)
    // oder der Block zu kurz für den Kanal ist.
    std::optional<double> decode(const Channel& channel, std::span<const std::uint16_t> regs);

}  // namespace gateway