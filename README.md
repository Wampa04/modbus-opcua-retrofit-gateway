# Retrofit-Gateway

Retrofit-Gateway für Brownfield-Maschinen: Das Gateway fragt Modbus-TCP-Slaves zyklisch ab und stellt die Werte über einen OPC-UA-Server bereit (optional mit Basic256Sha256/SignAndEncrypt, Benutzeranmeldung und Liste vertrauenswürdiger Clients). Dazu gehören eine Slave-Firmware für den WT32-ETH01, Simulations- und Messskripte sowie die Ergebnistabellen der Messreihen.

## Inhalt

| Ordner | Inhalt |
| --- | --- |
| `gateway/` | Gateway in C++ (CMake), Konfiguration als TOML in `gateway/config/`, Tests in `gateway/tests/` |
| `firmware/` | Modbus-TCP-Slave für den WT32-ETH01 mit DS18B20 und MPU-6050 (PlatformIO, Arduino) |
| `tools/` | simulierte Slaves (`sim_slaves.py`), Messclient, Zertifikatsskripte, Konfigurationsgenerator |
| `tools/measurement/` | Messreihen: Durchläufe auf dem Raspberry Pi steuern, Mitschnitte auswerten, Tabellen schreiben; Tests in `tests/` |
| `measurements/results/` | Ergebnistabellen (CSV) der Auswertung: Latenz, Ressourcen, Zuverlässigkeit, Verschlüsselungsaufwand |

Rohdaten der Messläufe (Mitschnitte, Logs) sind nicht enthalten.

## Gateway bauen und starten

Voraussetzungen: CMake, ein C++-Compiler mit C++23, open62541 ab 1.4, libmodbus ab 3.1 und toml++ ab 3.4 (unter Debian/Raspberry Pi OS `libmodbus-dev`, `libtomlplusplus-dev`).

```
cmake -S gateway -B gateway/build-release -DCMAKE_BUILD_TYPE=Release
cmake --build gateway/build-release -j4
gateway/build-release/gateway                  # nutzt gateway/config/gateway.toml
```

Zertifikate, Schlüssel und die Benutzerdatei liegen außerhalb des Repositorys (`~/gateway-pki/`, Pfade in `gateway.toml`); `tools/make_server_cert.sh` und `tools/make_client_cert.py` erzeugen sie.

## Testen ohne Hardware

```
pip install -r tools/requirements.txt
python tools/sim_slaves.py --count 19                    # simulierte Modbus-Slaves
python -m unittest discover -s tools/measurement/tests   # Tests der Messskripte
```

## Messreihen

| Skript | Aufgabe |
| --- | --- |
| `pi_run.sh` | Pi-Seite eines Durchlaufs: Drosselung prüfen, Mitschnitt, Gateway, CPU und Arbeitsspeicher (per SSH aufgerufen) |
| `run.py` | ein Durchlauf, nur messen |
| `series.py` | alle Durchläufe, nur messen; setzt nach einem Abbruch fort |
| `analyse.py` | nur auswerten; schreibt Tabellen nach `measurements/results/` |
| `measure_all.py` | ruft `series.py`, dann `analyse.py` |

Adressen des Messaufbaus (Pi, Slaves, Desktop-Rechner) stehen in `tools/measurement/layout.py` und `gateway/config/`.

## Lizenz

- **Code** (`gateway/`, `firmware/`, `tools/`): [PolyForm Noncommercial 1.0.0](LICENSE.md). Private Nutzung, Forschung, Lehre und gemeinnützige Einrichtungen sind frei; gewerbliche Nutzung ist nicht gestattet. Eine Lizenz für gewerbliche Nutzung gibt es auf Anfrage beim Autor, Oliver Berndt.
- **Messergebnisse und Dokumentation** (`measurements/results/`, dieses README): [CC BY-NC 4.0](measurements/results/LICENSE.txt).

Abhängigkeiten stehen unter ihren eigenen Lizenzen und sind nicht Teil dieses Repositorys:

| Abhängigkeit | Verwendet in | Lizenz |
| --- | --- | --- |
| open62541 | Gateway | MPL-2.0 |
| libmodbus | Gateway | LGPL-2.1 oder später |
| toml++ | Gateway | MIT |
| modbus-esp8266 | Firmware | BSD-3-Clause |
| OneWire | Firmware | MIT-artige Lizenz |
| DallasTemperature | Firmware | MIT |
| pymodbus | Tools | BSD-3-Clause |
| asyncua | Tools | LGPL-3.0 |
