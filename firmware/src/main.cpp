// Firmware WT32-ETH01, step 4: Modbus TCP slave with sensors and vibration.
// Like step 3, plus a vibration value from the MPU-6050: the sensor samples
// at 1 kHz and writes into its FIFO; from every 1,000 samples (1 s) the
// firmware computes the RMS of the fluctuation without gravity.
//
// Wiring:
//   MPU-6050  SDA -> IO33, SCL -> IO32, VCC -> 3V3, GND -> GND
//   DS18B20   data -> IO4 (4.7 kOhm to 3V3), VDD -> 3V3, GND -> GND
//
// Register map (addresses from 0, port 502), provisional:
//   Input register 0     counter, increases by 1 every second
//   Input register 1..2  runtime in seconds, 32 bit (1 = high half)
//   Input register 3     temperature in 1/100 degrees Celsius, signed
//   Input register 4..6  acceleration X, Y, Z in mg, signed
//   Input register 7     vibration in mg: RMS over 1 s, per axis without
//                        the mean, the three axes combined
//   Holding register 0   freely writable, for write tests
// Signed values are stored in two's complement. If a sensor delivers no
// value, the register holds 0x8000 (-32768).

#include <Arduino.h>
#include <DallasTemperature.h>
#include <ETH.h>
#include <ModbusIP_ESP8266.h>
#include <OneWire.h>
#include <Wire.h>
#include <math.h>

namespace
{
    const IPAddress kLocalIp(192, 168, 0, 120);
    const IPAddress kRouter(192, 168, 0, 1); // address of the router, please check
    const IPAddress kSubnetMask(255, 255, 255, 0);

    // Pins
    const int kI2cSda = 33;
    const int kI2cScl = 32;
    const int kOneWirePin = 4;

    // MPU-6050 (I2C address 0x68 if AD0 is open or tied to GND)
    const uint8_t kMpuAddress = 0x68;
    const uint8_t kMpuRegSampleRateDiv = 0x19;
    const uint8_t kMpuRegConfig = 0x1A;
    const uint8_t kMpuRegAccelConfig = 0x1C;
    const uint8_t kMpuRegFifoEnable = 0x23;
    const uint8_t kMpuRegIntEnable = 0x38;
    const uint8_t kMpuRegIntStatus = 0x3A;
    const uint8_t kMpuRegAccelXoutH = 0x3B;
    const uint8_t kMpuRegUserCtrl = 0x6A;
    const uint8_t kMpuRegPowerMgmt1 = 0x6B;
    const uint8_t kMpuRegFifoCountH = 0x72;
    const uint8_t kMpuRegFifoRw = 0x74;
    const uint8_t kMpuRegWhoAmI = 0x75;
    const uint8_t kMpuIntFifoOverflow = 0x10;
    const float kMpuLsbPerG = 16384.0f; // range +/-2 g

    // FIFO and vibration
    const uint16_t kFifoSizeBytes = 1024;
    const uint16_t kBytesPerSample = 6; // X, Y, Z, 16 bits each
    const uint16_t kSamplesPerRead = 20; // 120 bytes, fits into the I2C buffer (128 bytes)
    const uint16_t kVibrationWindowSamples = 1000; // 1 s at 1 kHz

    // Register
    const uint16_t kIregCounter = 0;
    const uint16_t kIregUptimeHigh = 1;
    const uint16_t kIregUptimeLow = 2;
    const uint16_t kIregTemperature = 3;
    const uint16_t kIregAccelX = 4; // 5 = Y, 6 = Z
    const uint16_t kIregVibration = 7;
    const uint16_t kHregWriteTest = 0;
    const int16_t kInvalidValue = INT16_MIN; // 0x8000

    // Timing
    const uint32_t kCounterIntervalMs = 1000;
    const uint32_t kAccelIntervalMs = 100;
    const uint32_t kFifoIntervalMs = 5; // at 1 kHz about 5 samples per read, the FIFO holds 170 ms
    const uint32_t kStatusIntervalMs = 5000;

    ModbusIP modbus;
    OneWire oneWire(kOneWirePin);
    DallasTemperature temperatureSensor(&oneWire);

    bool ethStarted = false;
    bool mpuFound = false;
    bool temperatureFound = false;
    uint16_t counter = 0;
    uint32_t lastCounterMs = 0;
    uint32_t lastAccelMs = 0;
    uint32_t lastFifoMs = 0;
    uint32_t lastStatusMs = 0;
    uint32_t temperatureRequestMs = 0;
    uint16_t temperatureWaitMs = 0;
    int16_t temperatureCenti = kInvalidValue;
    int16_t accelMg[3] = {kInvalidValue, kInvalidValue, kInvalidValue};

    // Sums for the current window; mean and variance per axis follow from them.
    struct VibrationWindow
    {
        int64_t sum[3];
        int64_t sumSquares[3];
        uint16_t samples;
        uint32_t startMs;
    };

    VibrationWindow window = {};
    int16_t vibrationMg = kInvalidValue;
    uint32_t lastWindowDurationMs = 0;
    uint32_t fifoOverflows = 0;

    void onNetworkEvent(WiFiEvent_t event)
    {
        const char* name = nullptr;
        switch (event)
        {
        case ARDUINO_EVENT_ETH_START: name = "ETH_START";
            break;
        case ARDUINO_EVENT_ETH_STOP: name = "ETH_STOP";
            break;
        case ARDUINO_EVENT_ETH_CONNECTED: name = "ETH_CONNECTED";
            break;
        case ARDUINO_EVENT_ETH_DISCONNECTED: name = "ETH_DISCONNECTED";
            break;
        case ARDUINO_EVENT_ETH_GOT_IP: name = "ETH_GOT_IP";
            break;
        default: return;
        }
        Serial.printf("LOG t=%lu ms event %s\n", static_cast<unsigned long>(millis()), name);
    }

    uint16_t onWriteTest(TRegister* reg, uint16_t value)
    {
        Serial.printf("LOG t=%lu ms holding register 0 written: %u\n",
                      static_cast<unsigned long>(millis()), value);
        (void)reg;
        return value;
    }

    void setSignedIreg(uint16_t address, int16_t value)
    {
        modbus.Ireg(address, static_cast<uint16_t>(value));
    }

    // ---------- MPU-6050 ----------

    bool mpuWrite(uint8_t reg, uint8_t value)
    {
        Wire.beginTransmission(kMpuAddress);
        Wire.write(reg);
        Wire.write(value);
        return Wire.endTransmission() == 0;
    }

    bool mpuRead(uint8_t reg, uint8_t* buffer, size_t length)
    {
        Wire.beginTransmission(kMpuAddress);
        Wire.write(reg);
        if (Wire.endTransmission(false) != 0)
        {
            return false;
        }
        if (Wire.requestFrom(kMpuAddress, static_cast<uint8_t>(length)) != length)
        {
            return false;
        }
        for (size_t i = 0; i < length; ++i)
        {
            buffer[i] = Wire.read();
        }
        return true;
    }

    int16_t toInt16(const uint8_t* bytes)
    {
        return static_cast<int16_t>((bytes[0] << 8) | bytes[1]);
    }

    void resetWindow()
    {
        window = {};
    }

    // Empties the FIFO and restarts it; the current window is discarded.
    bool resetFifo()
    {
        resetWindow();
        return mpuWrite(kMpuRegUserCtrl, 0x04) // FIFO_RESET (takes effect with FIFO_EN = 0)
            && mpuWrite(kMpuRegUserCtrl, 0x40); // FIFO_EN
    }

    void setupMpu()
    {
        Wire.begin(kI2cSda, kI2cScl, 400000);
        uint8_t whoAmI = 0;
        const bool answered = mpuRead(kMpuRegWhoAmI, &whoAmI, 1);
        Serial.printf("LOG MPU-6050: answered=%d WHO_AM_I=0x%02X (expected 0x68)\n",
                      answered, whoAmI);
        if (!answered)
        {
            return;
        }
        // Wake up with the gyroscope clock (more accurate than the internal
        // oscillator according to the datasheet), sample rate 1 kHz (DLPF on:
        // 1 kHz / (1 + 0)), low-pass 184 Hz, range +/-2 g, only acceleration into the FIFO.
        mpuFound = mpuWrite(kMpuRegPowerMgmt1, 0x01)
            && mpuWrite(kMpuRegSampleRateDiv, 0x00)
            && mpuWrite(kMpuRegConfig, 0x01)
            && mpuWrite(kMpuRegAccelConfig, 0x00)
            && mpuWrite(kMpuRegIntEnable, kMpuIntFifoOverflow)
            && mpuWrite(kMpuRegFifoEnable, 0x08)
            && resetFifo();
        Serial.printf("LOG MPU-6050 configured: %d\n", mpuFound);
    }

    void updateAccel()
    {
        uint8_t raw[6];
        const bool ok = mpuFound && mpuRead(kMpuRegAccelXoutH, raw, sizeof(raw));
        for (int axis = 0; axis < 3; ++axis)
        {
            if (ok)
            {
                const int16_t counts = toInt16(raw + 2 * axis);
                accelMg[axis] = static_cast<int16_t>(lroundf(counts * 1000.0f / kMpuLsbPerG));
            }
            else
            {
                accelMg[axis] = kInvalidValue;
            }
            setSignedIreg(kIregAccelX + axis, accelMg[axis]);
        }
    }

    void setVibrationInvalid()
    {
        vibrationMg = kInvalidValue;
        setSignedIreg(kIregVibration, vibrationMg);
    }

    // RMS of the fluctuation: per axis the variance around the window's mean
    // (this removes gravity), then the square root of the sum of the three
    // variances.
    void finishWindow(uint32_t now)
    {
        const int64_t n = window.samples;
        double variance = 0.0;
        for (int axis = 0; axis < 3; ++axis)
        {
            // n * sum(x^2) - (sum x)^2 = n^2 * variance, exact in 64 bits
            const int64_t scaled = n * window.sumSquares[axis] - window.sum[axis] * window.sum[axis];
            variance += static_cast<double>(scaled) / static_cast<double>(n * n);
        }
        const double rmsMg = sqrt(variance) * 1000.0 / kMpuLsbPerG;
        vibrationMg = static_cast<int16_t>(rmsMg > 32767.0 ? 32767 : lround(rmsMg));
        setSignedIreg(kIregVibration, vibrationMg);
        lastWindowDurationMs = now - window.startMs;
        resetWindow();
    }

    void addSample(const uint8_t* raw, uint32_t now)
    {
        if (window.samples == 0)
        {
            window.startMs = now;
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            const int64_t counts = toInt16(raw + 2 * axis);
            window.sum[axis] += counts;
            window.sumSquares[axis] += counts * counts;
        }
        if (++window.samples >= kVibrationWindowSamples)
        {
            finishWindow(now);
        }
    }

    void updateVibration(uint32_t now)
    {
        if (!mpuFound)
        {
            return;
        }
        uint8_t status = 0;
        uint8_t countRaw[2];
        if (!mpuRead(kMpuRegIntStatus, &status, 1) || !mpuRead(kMpuRegFifoCountH, countRaw, 2))
        {
            setVibrationInvalid();
            resetFifo();
            return;
        }
        const uint16_t fifoBytes = (countRaw[0] << 8) | countRaw[1];
        if ((status & kMpuIntFifoOverflow) || fifoBytes >= kFifoSizeBytes)
        {
            // Overflow: data is missing and the order X, Y, Z is no longer certain.
            ++fifoOverflows;
            setVibrationInvalid();
            resetFifo();
            return;
        }
        uint16_t samples = fifoBytes / kBytesPerSample;
        uint8_t buffer[kSamplesPerRead * kBytesPerSample];
        while (samples > 0)
        {
            const uint16_t chunk = samples < kSamplesPerRead ? samples : kSamplesPerRead;
            if (!mpuRead(kMpuRegFifoRw, buffer, chunk * kBytesPerSample))
            {
                setVibrationInvalid();
                resetFifo();
                return;
            }
            for (uint16_t i = 0; i < chunk; ++i)
            {
                addSample(buffer + i * kBytesPerSample, now);
            }
            samples -= chunk;
        }
    }

    // ---------- DS18B20 ----------

    void setupTemperature()
    {
        temperatureSensor.begin();
        const uint8_t count = temperatureSensor.getDS18Count();
        Serial.printf("LOG DS18B20: %u sensor(s) found\n", count);
        temperatureFound = count > 0;
        if (!temperatureFound)
        {
            return;
        }
        temperatureSensor.setResolution(12);
        // Measure without blocking so that the Modbus server keeps answering
        // during the conversion (up to 750 ms).
        temperatureSensor.setWaitForConversion(false);
        temperatureWaitMs = temperatureSensor.millisToWaitForConversion();
        temperatureSensor.requestTemperatures();
        temperatureRequestMs = millis();
    }

    void updateTemperature(uint32_t now)
    {
        if (!temperatureFound || now - temperatureRequestMs < temperatureWaitMs)
        {
            return;
        }
        const float celsius = temperatureSensor.getTempCByIndex(0);
        temperatureCenti = (celsius == DEVICE_DISCONNECTED_C)
                               ? kInvalidValue
                               : static_cast<int16_t>(lroundf(celsius * 100.0f));
        setSignedIreg(kIregTemperature, temperatureCenti);
        temperatureSensor.requestTemperatures();
        temperatureRequestMs = now;
    }
} // namespace

void setup()
{
    Serial.begin(115200);
    delay(500);
    WiFi.onEvent(onNetworkEvent);

    // Default parameters from the wt32-eth01 board definition.
    ethStarted = ETH.begin();
    Serial.printf("LOG ETH.begin() = %d\n", ethStarted);
    if (!ethStarted)
    {
        return;
    }
    const bool configured = ETH.config(kLocalIp, kRouter, kSubnetMask);
    Serial.printf("LOG ETH.config() = %d\n", configured);
    Serial.printf("LOG MAC address %s\n", ETH.macAddress().c_str());

    modbus.server(); // default port 502
    modbus.addIreg(kIregCounter, 0);
    modbus.addIreg(kIregUptimeHigh, 0);
    modbus.addIreg(kIregUptimeLow, 0);
    modbus.addIreg(kIregTemperature, static_cast<uint16_t>(kInvalidValue));
    modbus.addIreg(kIregAccelX, static_cast<uint16_t>(kInvalidValue), 3);
    modbus.addIreg(kIregVibration, static_cast<uint16_t>(kInvalidValue));
    modbus.addHreg(kHregWriteTest, 0);
    modbus.onSetHreg(kHregWriteTest, onWriteTest);
    Serial.println("LOG Modbus TCP server started, port 502");

    setupMpu();
    setupTemperature();
}

void loop()
{
    if (!ethStarted)
    {
        delay(1000);
        return;
    }

    modbus.task();

    const uint32_t now = millis();
    if (now - lastCounterMs >= kCounterIntervalMs)
    {
        lastCounterMs = now;
        ++counter;
        const uint32_t uptimeSeconds = now / 1000;
        modbus.Ireg(kIregCounter, counter);
        modbus.Ireg(kIregUptimeHigh, static_cast<uint16_t>(uptimeSeconds >> 16));
        modbus.Ireg(kIregUptimeLow, static_cast<uint16_t>(uptimeSeconds & 0xFFFF));
    }
    if (now - lastFifoMs >= kFifoIntervalMs)
    {
        lastFifoMs = now;
        updateVibration(now);
    }
    if (now - lastAccelMs >= kAccelIntervalMs)
    {
        lastAccelMs = now;
        updateAccel();
    }
    updateTemperature(now);

    if (now - lastStatusMs >= kStatusIntervalMs)
    {
        lastStatusMs = now;
        Serial.printf("LOG t=%lu ms linkUp=%d counter=%u temp=%d (1/100 C) "
                      "accel X=%d Y=%d Z=%d mg vib=%d mg window=%lu ms overflows=%lu\n",
                      static_cast<unsigned long>(now), ETH.linkUp(), counter,
                      temperatureCenti, accelMg[0], accelMg[1], accelMg[2], vibrationMg,
                      static_cast<unsigned long>(lastWindowDurationMs),
                      static_cast<unsigned long>(fifoOverflows));
    }
    delay(1);
}
