"""Capture scenarios for the protocol analysis of Modbus TCP.

Usage: python modbus_analyse.py <scenario>
Scenarios: polling, write, exception, cable
Wireshark records on the desktop computer while it runs.
"""
import sys
import time

from pymodbus.client import ModbusTcpClient

HOST = "192.168.0.120"
PORT = 502


def polling(client):
    # Normal polling: all input registers 0 to 7, ten times at one-second intervals
    for i in range(10):
        rr = client.read_input_registers(0, count=8)
        print(f"poll {i + 1}: {rr if rr.isError() else rr.registers}")
        time.sleep(1)


def write(client):
    # Write to holding register 0 (FC 06), then read back to check (FC 03)
    wr = client.write_register(0, 1234)
    print(f"write: {wr}")
    time.sleep(1)
    rr = client.read_holding_registers(0, count=1)
    print(f"read back: {rr if rr.isError() else rr.registers}")


def exception(client):
    # Error case: input register 100 does not exist, an exception response is expected
    rr = client.read_input_registers(100, count=1)
    print(f"exception test: {rr}")


def cable(client):
    # 60 s of polling; meanwhile pull the cable at the WT32 for about 5 s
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
