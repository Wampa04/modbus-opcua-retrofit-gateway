"""Simulated Modbus TCP slaves for the gateway's scalability tests.

Usage: python sim_slaves.py [--count 19] [--base-port 5020] [--bind 0.0.0.0]

Starts --count slaves on the ports base-port, base-port + 1, ... Each slave has the
same register map as the real slave (input registers 0 to 7):
  0     counter, increases by 1 every second
  1, 2  runtime in seconds, 32 bit, high word first
  3     temperature in 1/100 °C (different per slave so that the slaves can be told apart)
  4..6  acceleration X, Y, Z in mg, two's complement
  7     vibration in mg

Only function code 04 (Read Input Registers) is answered, as used by the gateway;
other function codes get exception 01, addresses outside 0 to 7 exception 02.
Standard library only, so the script runs independently of the pymodbus version.
Stop with Ctrl+C.
"""
import argparse
import asyncio
import struct
import time

REGISTER_COUNT = 8
FC_READ_INPUT_REGISTERS = 0x04
EXC_ILLEGAL_FUNCTION = 0x01
EXC_ILLEGAL_DATA_ADDRESS = 0x02
EXC_ILLEGAL_DATA_VALUE = 0x03


def registers(index: int, start: float) -> list[int]:
    """Current register values of the slave with number index."""
    uptime = int(time.monotonic() - start)
    temperature = 2400 + 10 * index  # 24.00 °C, 24.10 °C, ...
    accel = (1007, -4, 215)
    return [
        uptime & 0xFFFF,           # counter: ticks every second like on the real slave
        (uptime >> 16) & 0xFFFF,
        uptime & 0xFFFF,
        temperature & 0xFFFF,
        *(a & 0xFFFF for a in accel),
        5,
    ]


def exception_pdu(function_code: int, code: int) -> bytes:
    return struct.pack(">BB", function_code | 0x80, code)


def handle_pdu(pdu: bytes, index: int, start: float) -> bytes:
    """Answers a request (PDU without MBAP header)."""
    function_code = pdu[0]
    if function_code != FC_READ_INPUT_REGISTERS:
        return exception_pdu(function_code, EXC_ILLEGAL_FUNCTION)
    if len(pdu) != 5:
        return exception_pdu(function_code, EXC_ILLEGAL_DATA_VALUE)
    address, count = struct.unpack(">HH", pdu[1:5])
    if not 1 <= count <= 125:
        return exception_pdu(function_code, EXC_ILLEGAL_DATA_VALUE)
    if address + count > REGISTER_COUNT:
        return exception_pdu(function_code, EXC_ILLEGAL_DATA_ADDRESS)
    values = registers(index, start)[address:address + count]
    return struct.pack(f">BB{count}H", function_code, 2 * count, *values)


async def serve_client(reader, writer, index: int, start: float, name: str):
    peer = writer.get_extra_info("peername")
    print(f"{name}: connection from {peer[0]}:{peer[1]}")
    try:
        while True:
            # MBAP header: transaction ID, protocol ID, length, unit ID
            header = await reader.readexactly(7)
            transaction_id, protocol_id, length, unit_id = struct.unpack(">HHHB", header)
            if length < 2:
                break  # invalid length: close the connection
            pdu = await reader.readexactly(length - 1)
            if protocol_id != 0:
                continue  # not Modbus: discard
            response = handle_pdu(pdu, index, start)
            writer.write(struct.pack(">HHHB", transaction_id, 0, len(response) + 1, unit_id) + response)
            await writer.drain()
    except (asyncio.IncompleteReadError, ConnectionError):
        pass
    finally:
        print(f"{name}: connection from {peer[0]}:{peer[1]} closed")
        writer.close()


async def main():
    parser = argparse.ArgumentParser(description="Simulated Modbus TCP slaves")
    parser.add_argument("--count", type=int, default=19, help="number of slaves (default 19)")
    parser.add_argument("--base-port", type=int, default=5020, help="port of the first slave")
    parser.add_argument("--bind", default="0.0.0.0", help="address to listen on")
    args = parser.parse_args()

    start = time.monotonic()
    servers = []
    for index in range(args.count):
        port = args.base_port + index
        name = f"Sim{index + 1:02d}"

        async def handler(reader, writer, index=index, name=name):
            await serve_client(reader, writer, index, start, name)

        servers.append(await asyncio.start_server(handler, args.bind, port))
        print(f"{name}: listening on {args.bind}:{port}")

    await asyncio.gather(*(server.serve_forever() for server in servers))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("stopped")
