// Letzter gelesener Registerstand des Slaves mit Zeitpunkt und Qualität.
// Der Abfrage-Thread schreibt, der OPC-UA-Server liest; ein Mutex trennt beide.
#pragma once

#include "decoder.hpp"

#include <array>
#include <cstdint>
#include <mutex>

namespace gateway {

enum class SampleQuality {
    WaitingForData,  // noch keine Antwort seit dem Start
    Good,            // letzte Abfrage beantwortet
    LastUsable,      // letzte Abfrage ohne Antwort, Slave noch nicht als ausgefallen erkannt
    NoCommunication, // Slave als ausgefallen erkannt (L-Z5)
    DeviceError,     // Slave antwortet mit Exception-Code
};

struct Sample {
    std::array<std::uint16_t, kRegisterCount> regs{};
    std::int64_t sourceTime = 0;  // UA_DateTime der letzten beantworteten Abfrage
    SampleQuality quality = SampleQuality::WaitingForData;
};

class ValueStore {
public:
    void storeGood(const std::array<std::uint16_t, kRegisterCount>& regs, std::int64_t time) {
        std::scoped_lock lock{mutex_};
        sample_.regs = regs;
        sample_.sourceTime = time;
        sample_.quality = SampleQuality::Good;
    }

    // Behält die letzten Registerwerte und ihren Zeitstempel, ändert nur die Qualität
    void storeQuality(SampleQuality quality) {
        std::scoped_lock lock{mutex_};
        if (sample_.quality == SampleQuality::WaitingForData && quality == SampleQuality::LastUsable) {
            return;  // ohne je einen Wert gelesen zu haben, gibt es keinen letzten brauchbaren
        }
        sample_.quality = quality;
    }

    Sample get() const {
        std::scoped_lock lock{mutex_};
        return sample_;
    }

private:
    mutable std::mutex mutex_;
    Sample sample_;
};

}  // namespace gateway
