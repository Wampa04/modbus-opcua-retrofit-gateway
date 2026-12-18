// Last register values read from a slave, with timestamp and quality.
// The polling thread writes, the OPC UA server reads; a mutex separates the two.
#pragma once

#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace gateway {

enum class SampleQuality {
    WaitingForData,  // no response yet since startup
    Good,            // last poll answered
    LastUsable,      // last poll unanswered, slave not yet detected as offline
    NoCommunication, // slave detected as offline (L-Z5)
    DeviceError,     // slave responds with an exception code
};

struct Sample {
    std::vector<std::uint16_t> regs;
    std::int64_t sourceTime = 0;  // UA_DateTime of the last answered poll
    SampleQuality quality = SampleQuality::WaitingForData;
};

class ValueStore {
public:
    void storeGood(std::span<const std::uint16_t> regs, std::int64_t time) {
        std::scoped_lock lock{mutex_};
        sample_.regs.assign(regs.begin(), regs.end());
        sample_.sourceTime = time;
        sample_.quality = SampleQuality::Good;
    }

    // Keeps the last register values and their timestamp, changes only the quality
    void storeQuality(SampleQuality quality) {
        std::scoped_lock lock{mutex_};
        if (sample_.quality == SampleQuality::WaitingForData && quality == SampleQuality::LastUsable) {
            return;  // without ever having read a value, there is no last usable one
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
