"""Mitschnitt-Szenarien für die Protokollanalyse von Modbus TCP.

Aufruf: python modbus_analyse.py <szenario>
Szenarien: polling, write, exception, cable
Während des Laufs zeichnet Wireshark auf dem Desktop-Rechner auf.
"""
import sys
import time

from pymodbus.client import ModbusTcpClient

HOST = "192.168.0.120"
PORT = 502


def polling(client):
    # Normales Polling: alle Input Register 0 bis 7, zehnmal im Sekundentakt
    for i in range(10):
        rr = client.read_input_registers(0, count=8)
        print(f"poll {i + 1}: {rr if rr.isError() else rr.registers}")
        time.sleep(1)


def write(client):
    # Schreiben auf Holding Register 0 (FC 06), danach zur Kontrolle lesen (FC 03)
    wr = client.write_register(0, 1234)
    print(f"write: {wr}")
    time.sleep(1)
    rr = client.read_holding_registers(0, count=1)
    print(f"read back: {rr if rr.isError() else rr.registers}")


def exception(client):
    # Fehlerfall: Input Register 100 gibt es nicht, erwartet wird eine Exception-Antwort
    rr = client.read_input_registers(100, count=1)
    print(f"exception test: {rr}")


def cable(client):
    # 60 s Polling; währenddessen das Kabel am WT32 für etwa 5 s ziehen
    print("polling for 60 s, pull the cable at the WT32 for about 5 s")
    start = time.time()
    while time.time() - start < 60:
        t = time.time() - start
        try:
            if not client.connected:
                print(f"{t:5.1f} s reconnect: {client.connect()}")
            rr = client.read_input_registers(0, count=1)
            print(f"{t:5.1f} s {rr if rr.isError() else rr.registers}")
        except Exception as exc:
            print(f"{t:5.1f} s error: {exc}")
        time.sleep(1)


SCENARIOS = {"polling": polling, "write": write, "exception": exception, "cable": cable}

if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in SCENARIOS:
        print(f"usage: python modbus_analyse.py [{'|'.join(SCENARIOS)}]")
        sys.exit(1)
    client = ModbusTcpClient(HOST, port=PORT)
    print(f"connect: {client.connect()}")
    try:
        SCENARIOS[sys.argv[1]](client)
    finally:
        client.close()
        print("closed")
