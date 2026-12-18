"""Test client for the Modbus TCP slave on the WT32-ETH01.

Reads input registers 0 to 7 (counter, runtime, temperature, acceleration,
vibration) once per second and writes a test value into holding register 0
at the start. Runs until stopped with Ctrl+C.

Usage: python modbus_test.py [IP address]   (default: 192.168.0.120)
Requires: pip install pymodbus==3.16.1
"""

import sys
import time

from pymodbus.client import ModbusTcpClient

HOST = sys.argv[1] if len(sys.argv) > 1 else "192.168.0.120"
PORT = 502
WRITE_TEST_VALUE = 1234
INVALID = -32768  # 0x8000: sensor delivers no value


def signed(value: int) -> int:
    """Converts a 16-bit two's complement register into an integer."""
    return value - 0x10000 if value & 0x8000 else value


def fmt(value: int, scale: float, unit: str, digits: int = 2) -> str:
    return "---" if value == INVALID else f"{value / scale:.{digits}f} {unit}"


def main() -> int:
    client = ModbusTcpClient(HOST, port=PORT, timeout=2)
    if not client.connect():
        print(f"No connection to {HOST}:{PORT}")
        return 1
    print(f"Connected to {HOST}:{PORT}")

    try:
        # Write test: function code 06 (Write Single Register).
        result = client.write_register(0, WRITE_TEST_VALUE)
        if result.isError():
            print(f"Write failed: {result}")
        else:
            echo = client.read_holding_registers(0, count=1)
            print(f"Holding register 0 written: {WRITE_TEST_VALUE}, "
                  f"read back: {echo.registers[0] if not echo.isError() else echo}")

        # Read test: function code 04 (Read Input Registers), addresses 0 to 7.
        while True:
            result = client.read_input_registers(0, count=8)
            if result.isError():
                print(f"Read failed: {result}")
            else:
                regs = result.registers
                uptime = (regs[1] << 16) | regs[2]
                temp = signed(regs[3])
                ax, ay, az = (signed(r) for r in regs[4:7])
                vib = signed(regs[7])
                print(f"counter={regs[0]:5d}  uptime={uptime} s  "
                      f"temp={fmt(temp, 100, '°C')}  "
                      f"X={fmt(ax, 1000, 'g')}  Y={fmt(ay, 1000, 'g')}  Z={fmt(az, 1000, 'g')}  "
                      f"vib={fmt(vib, 1, 'mg', 0)}")
            time.sleep(1)
    except KeyboardInterrupt:
        pass
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
