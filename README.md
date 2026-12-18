# Modbus/OPC UA Retrofit Gateway

Retrofit gateway for brownfield machines: the gateway polls Modbus TCP slaves cyclically and serves the values through an OPC UA server (optionally with Basic256Sha256/SignAndEncrypt, user login and a list of trusted clients). The repository also contains slave firmware for the WT32-ETH01, simulation and measurement scripts, and the result tables of the measurement series.

## Contents

| Folder | Contents |
| --- | --- |
| `gateway/` | Gateway in C++ (CMake), configuration as TOML in `gateway/config/`, tests in `gateway/tests/` |
| `firmware/` | Modbus TCP slave for the WT32-ETH01 with DS18B20 and MPU-6050 (PlatformIO, Arduino) |
| `tools/` | simulated slaves (`sim_slaves.py`), measurement client, certificate scripts, config generator |
| `tools/measurement/` | measurement series: control runs on the Raspberry Pi, analyse captures, write tables; tests in `tests/` |
| `measurements/results/` | result tables (CSV) of the analysis: latency, resources, reliability, encryption overhead |

Raw data of the measurement runs (captures, logs) is not included.

## Building and running the gateway

Requirements: CMake, a C++ compiler with C++23, open62541 1.4 or later, libmodbus 3.1 or later and toml++ 3.4 or later (on Debian/Raspberry Pi OS: `libmodbus-dev`, `libtomlplusplus-dev`).

```
cmake -S gateway -B gateway/build-release -DCMAKE_BUILD_TYPE=Release
cmake --build gateway/build-release -j4
gateway/build-release/gateway                  # uses gateway/config/gateway.toml
```

Certificates, keys and the user file live outside the repository (`~/gateway-pki/`, paths in `gateway.toml`); `tools/make_server_cert.sh` and `tools/make_client_cert.py` create them.

## Testing without hardware

```
pip install -r tools/requirements.txt
python tools/sim_slaves.py --count 19                    # simulated Modbus slaves
python -m unittest discover -s tools/measurement/tests   # tests of the measurement scripts
```

## Measurement series

| Script | Purpose |
| --- | --- |
| `pi_run.sh` | Pi side of a run: check throttling, capture, gateway, CPU and memory (called via SSH) |
| `run.py` | one run, measuring only |
| `series.py` | all runs, measuring only; resumes after an interruption |
| `analyse.py` | analysis only; writes tables to `measurements/results/` |
| `measure_all.py` | calls `series.py`, then `analyse.py` |

Addresses of the test setup (Pi, slaves, desktop PC) are in `tools/measurement/layout.py` and `gateway/config/`.

## License

- **Code** (`gateway/`, `firmware/`, `tools/`): [PolyForm Noncommercial 1.0.0](LICENSE.md). Personal use, research, teaching and non-profit organisations are permitted; commercial use is not. A commercial license is available on request from the author, Oliver Berndt.
- **Measurement results and documentation** (`measurements/results/`, this README): [CC BY-NC 4.0](measurements/results/LICENSE.txt).

Dependencies are under their own licenses and are not part of this repository:

| Dependency | Used in | License |
| --- | --- | --- |
| open62541 | gateway | MPL-2.0 |
| libmodbus | gateway | LGPL-2.1 or later |
| toml++ | gateway | MIT |
| modbus-esp8266 | firmware | BSD-3-Clause |
| OneWire | firmware | MIT-style license |
| DallasTemperature | firmware | MIT |
| pymodbus | tools | BSD-3-Clause |
| asyncua | tools | LGPL-3.0 |
