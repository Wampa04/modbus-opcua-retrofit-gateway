"""Tests for extract.py: parsing the tshark output (without tshark, with lines as tshark produces them)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from extract import pair_modbus, parse_opcua_messages, parse_time, slave_of_port

T0 = 1_796_000_000.0  # 2026-12-01 ...


class ExtractTest(unittest.TestCase):
    def test_slave_of_port(self):
        self.assertEqual(slave_of_port(502), "ModbusSlave")
        self.assertEqual(slave_of_port(5020), "Sim01")
        self.assertEqual(slave_of_port(5038), "Sim19")

    def test_parse_time_formats(self):
        expected = 1_796_638_501.1234567
        for text in ("Dec  7, 2026 10:15:01.123456700 UTC", "2026-12-07T10:15:01.123456700Z",
                     "Dec 7, 2026 10:15:01.1234567 Coordinated Universal Time"):
            self.assertAlmostEqual(parse_time(text), expected, places=6, msg=text)

    def test_pair_modbus(self):
        # (time, srcport, dstport, trans_id): request to the slave, then response from the slave
        rows = [(T0, 40000, 502, 7), (T0 + 0.001, 40001, 5020, 7),
                (T0 + 0.002, 502, 40000, 7), (T0 + 0.003, 5020, 40001, 7),
                (T0 + 0.1, 40000, 502, 8)]  # last request without a response
        self.assertEqual(pair_modbus(rows), [("ModbusSlave", T0, T0 + 0.002), ("Sim01", T0 + 0.001, T0 + 0.003)])

    def test_pair_modbus_new_connection_reuses_trans_id(self):
        rows = [(T0, 40000, 502, 1), (T0 + 1, 40002, 502, 1), (T0 + 1.002, 502, 40002, 1)]
        self.assertEqual(pair_modbus(rows), [("ModbusSlave", T0 + 1, T0 + 1.002)])

    def test_parse_opcua_messages(self):
        rows = [(T0, "Dec  7, 2026 10:15:01.000000000 UTC|Dec  7, 2026 10:15:01.000000000 UTC"), (T0 + 1, "")]
        self.assertEqual(parse_opcua_messages(rows), [(T0, [1_796_638_501.0, 1_796_638_501.0])])


if __name__ == "__main__":
    unittest.main()
