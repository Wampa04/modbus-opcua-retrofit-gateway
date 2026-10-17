// Firmware WT32-ETH01, Schritt 4: Modbus-TCP-Slave mit Sensoren und Vibration.
// Wie Schritt 3, dazu ein Vibrationswert aus dem MPU-6050: Der Sensor tastet
// mit 1 kHz ab und schreibt in seinen FIFO; die Firmware bildet daraus je
// 1.000 Werte (1 s) den Effektivwert der Schwankung ohne Schwerkraft.
//
// Verdrahtung:
//   MPU-6050  SDA -> IO33, SCL -> IO32, VCC -> 3V3, GND -> GND
//   DS18B20   Daten -> IO4 (4,7 kOhm nach 3V3), VDD -> 3V3, GND -> GND
//
// Registerbelegung (Adressen ab 0, Port 502), vorlaeufig:
//   Input Register 0     Zaehler, steigt jede Sekunde um 1
//   Input Register 1..2  Laufzeit in Sekunden, 32 Bit (1 = obere Haelfte)
//   Input Register 3     Temperatur in 1/100 Grad Celsius, mit Vorzeichen
//   Input Register 4..6  Beschleunigung X, Y, Z in mg, mit Vorzeichen
//   Input Register 7     Vibration in mg: Effektivwert ueber 1 s, je Achse
//                        ohne Mittelwert, die drei Achsen zusammengefasst
//   Holding Register 0   frei beschreibbar, fuer Schreibtests
// Vorzeichenbehaftete Werte stehen im Zweierkomplement. Liefert ein Sensor
// keinen Wert, steht im Register 0x8000 (-32768).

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
    const IPAddress kRouter(192, 168, 0, 1); // Adresse des Routers, bitte pruefen
    const IPAddress kSubnetMask(255, 255, 255, 0);

    // Pins
    const int kI2cSda = 33;
    const int kI2cScl = 32;
    const int kOneWirePin = 4;

    // MPU-6050 (I2C-Adresse 0x68, wenn AD0 offen oder auf GND liegt)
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
    const float kMpuLsbPerG = 16384.0f; // Messbereich +/-2 g

    // FIFO und Vibration
    const uint16_t kFifoSizeBytes = 1024;
    const uint16_t kBytesPerSample = 6; // X, Y, Z je 16 Bit
    const uint16_t kSamplesPerRead = 20; // 120 Byte, passt in den I2C-Puffer (128 Byte)
    const uint16_t kVibrationWindowSamples = 1000; // 1 s bei 1 kHz

    // Register
    const uint16_t kIregCounter = 0;
    const uint16_t kIregUptimeHigh = 1;
    const uint16_t kIregUptimeLow = 2;
    const uint16_t kIregTemperature = 3;
    const uint16_t kIregAccelX = 4; // 5 = Y, 6 = Z
    const uint16_t kIregVibration = 7;
    const uint16_t kHregWriteTest = 0;
    const int16_t kInvalidValue = INT16_MIN; // 0x8000

    // Zeiten
    const uint32_t kCounterIntervalMs = 1000;
    const uint32_t kAccelIntervalMs = 100;
    const uint32_t kFifoIntervalMs = 5; // bei 1 kHz rund 5 Werte je Abruf, FIFO reicht fuer 170 ms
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

    // Summen fuer das laufende Fenster; daraus folgen Mittelwert und Varianz je Achse.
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

    // Leert den FIFO und startet ihn neu; das laufende Fenster wird verworfen.
    bool resetFifo()
    {
        resetWindow();
        return mpuWrite(kMpuRegUserCtrl, 0x04) // FIFO_RESET (wirkt bei FIFO_EN = 0)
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
        // Wecken mit dem Takt des Gyroskops (laut Datenblatt genauer als der
        // interne Oszillator), Abtastrate 1 kHz (DLPF an: 1 kHz / (1 + 0)),
        // Tiefpass 184 Hz, Messbereich +/-2 g, nur Beschleunigung in den FIFO.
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

    // Effektivwert der Schwankung: je Achse die Varianz um den Mittelwert des
    // Fensters (damit faellt die Schwerkraft heraus), dann die Wurzel aus der
    // Summe der drei Varianzen.
    void finishWindow(uint32_t now)
    {
        const int64_t n = window.samples;
        double variance = 0.0;
        for (int axis = 0; axis < 3; ++axis)
        {
            // n * Summe(x^2) - (Summe x)^2 = n^2 * Varianz, exakt in 64 Bit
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
            // Ueberlauf: Daten fehlen und die Reihenfolge X, Y, Z ist nicht mehr sicher.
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
        // Nicht blockierend messen, damit der Modbus-Server waehrend der
        // Wandlung (bis zu 750 ms) weiter antwortet.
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

    // Standardparameter aus der Board-Definition wt32-eth01.
    ethStarted = ETH.begin();
    Serial.printf("LOG ETH.begin() = %d\n", ethStarted);
    if (!ethStarted)
    {
        return;
    }
    const bool configured = ETH.config(kLocalIp, kRouter, kSubnetMask);
    Serial.printf("LOG ETH.config() = %d\n", configured);
    Serial.printf("LOG MAC address %s\n", ETH.macAddress().c_str());

    modbus.server(); // Standardport 502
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
