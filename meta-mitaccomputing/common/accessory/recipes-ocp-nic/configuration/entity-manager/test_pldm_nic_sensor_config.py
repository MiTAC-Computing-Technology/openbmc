#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the per-port template contract; schema validation runs separately.

Fixtures represent the PLDM NIC Port.Configuration properties. This is not a replacement
for an on-target Entity Manager / ExternalSensor integration test.
"""

import argparse
import json
import re
from pathlib import Path
import unittest


def port_properties(network, eid, number, **overrides):
    properties = {
        "NetID": network,
        "EID": eid,
        "PortNumber": number,
        "TemperatureEntityInstance": number + 1,
        "Manufacturer": "Broadcom",
        "PartNumber": "BCM957608-P2100G",
        "FRUValid": True,
        "HasTemperatureSensor": True,
    }
    properties.update(overrides)
    return properties


def matches_probe(properties, criteria):
    for name, expected in criteria.items():
        if name not in properties:
            return False
        actual = properties[name]
        if isinstance(expected, str):
            if not isinstance(actual, str) or re.search(expected, actual) is None:
                return False
        elif type(actual) is not type(expected) or actual != expected:
            return False
    return True


def substitute(value, properties):
    if isinstance(value, dict):
        return {key: substitute(item, properties) for key, item in value.items()}
    if isinstance(value, list):
        return [substitute(item, properties) for item in value]
    if not isinstance(value, str):
        return value
    # Entity Manager preserves the D-Bus type for an exact property token.
    for name in sorted(properties, key=len, reverse=True):
        token = "$" + name
        if value == token:
            return properties[name]
        value = value.replace(token, str(properties[name]))
    return value


class SensorConfigTests(unittest.TestCase):
    config_dir = Path(__file__).parent

    @classmethod
    def setUpClass(cls):
        cls.nic = json.loads(
            (cls.config_dir / "mitac_ocpnic_pldm_mctp_temperature.json").read_text()
        )
        cls.optical = json.loads(
            (cls.config_dir / "mitac_ocpnic_pldm_mctp_optical_temperature.json").read_text()
        )
        probe = cls.optical["Probe"]
        interface, arguments = probe.split("(", 1)
        if interface != "xyz.openbmc_project.PLDM.NIC.Port.Configuration":
            raise AssertionError("Optical Probe must match individual ports")
        cls.criteria = json.loads(arguments[:-1].replace("'", '"'))

    def records(self, ports):
        return [
            substitute(self.optical, properties)
            for properties in ports
            if matches_probe(properties, self.criteria)
        ]

    def test_port_counts_and_sparse_numbers(self):
        for numbers in ([], [1], [1, 2], [1, 2, 3, 4], [1, 3, 7]):
            with self.subTest(numbers=numbers):
                records = self.records([port_properties(1, 8, n) for n in numbers])
                self.assertEqual(len(records), len(numbers))
                for record, number in zip(records, numbers):
                    self.assertEqual(len(record["Exposes"]), 1)
                    sensor = record["Exposes"][0]
                    self.assertEqual(sensor["Name"], f"NIC_1_8_Port{number}_Optical_TEMP_C")
                    self.assertEqual(sensor["EntityInstance"], number + 1)
                    self.assertIsInstance(sensor["EntityInstance"], int)

    def test_reported_six_nic_topology(self):
        counts = {50: 1, 51: 1, 52: 2, 65: 1, 66: 1, 68: 2}
        ports = [
            port_properties(1, eid, number)
            for eid, count in counts.items()
            for number in range(1, count + 1)
        ]
        records = self.records(ports)
        self.assertEqual(len(records), 8)
        self.assertEqual(len({record["Name"] for record in records}), 8)

    def test_probe_requires_matching_fru(self):
        for override in (
            {"Manufacturer": "Other"},
            {"PartNumber": "BCM957414"},
            {"FRUValid": False},
        ):
            with self.subTest(override=override):
                self.assertEqual(self.records([port_properties(1, 8, 1, **override)]), [])

    def test_missing_temperature_pdr_keeps_optical_sensor(self):
        self.assertNotIn("HasTemperatureSensor", self.criteria)
        ports = [
            port_properties(1, 8, 1),
            port_properties(1, 8, 2, HasTemperatureSensor=False),
        ]
        records = self.records(ports)
        self.assertEqual(len(records), 2)
        self.assertEqual(records[1]["Exposes"][0]["Name"],
                         "NIC_1_8_Port2_Optical_TEMP_C")
        missing = port_properties(1, 8, 3)
        del missing["HasTemperatureSensor"]
        self.assertEqual(len(self.records([missing])), 1)

    def test_temporary_read_failure_does_not_remove_sensor(self):
        self.assertNotIn("TemperatureAvailable", self.criteria)
        for available in (False, True):
            self.assertEqual(len(self.records([
                port_properties(1, 8, 1, TemperatureAvailable=available)
            ])), 1)

    def test_network_identity_prevents_name_collisions(self):
        records = self.records([port_properties(1, 8, 1), port_properties(2, 8, 1)])
        self.assertEqual(len({record["Name"] for record in records}), 2)
        self.assertEqual(len({record["Exposes"][0]["Name"] for record in records}), 2)

    def test_optical_configuration_uses_existing_nic_inventory(self):
        self.assertNotIn("ConfigurationParent", self.nic)
        ports = [port_properties(1, 52, 1),
                 port_properties(1, 52, 2, HasTemperatureSensor=False),
                 port_properties(2, 52, 7)]
        records = self.records(ports)
        for record, properties in zip(records, ports):
            nic_name = substitute(self.nic["Name"], properties)
            nic_path = ("/xyz/openbmc_project/inventory/system/board/" +
                        re.sub(r"[^A-Za-z0-9_]", "_", nic_name))
            self.assertEqual(record["ConfigurationParent"], nic_path)
            self.assertNotIn("$", record["ConfigurationParent"])
        self.assertEqual(records[0]["ConfigurationParent"],
                         records[1]["ConfigurationParent"])
        self.assertNotEqual(records[1]["ConfigurationParent"],
                            records[2]["ConfigurationParent"])
        self.assertEqual(len({r["ConfigurationParent"] + "/" + r["Exposes"][0]["Name"]
                              for r in records}), len(ports))

    def test_optical_cache_identity_changes_from_old_board_template(self):
        # Entity Manager uses the template Name in the persisted record key.
        old_name = "Broadcom BCM57608 NIC $NetID $EID Port $PortNumber Optical"
        self.assertNotEqual(self.optical["Name"], old_name)
        self.assertTrue(self.optical["Name"].endswith("Sensor Configuration"))

    def test_asic_inventory_and_critical_defaults(self):
        self.assertEqual(len(self.nic["Exposes"]), 1)
        asic = self.nic["Exposes"][0]
        self.assertEqual(asic["Name"], "NIC_$NetID_$EID_ASIC_TEMP_C")
        self.assertEqual(asic["EntityInstance"], 1)
        asset = self.nic["xyz.openbmc_project.Inventory.Decorator.Asset"]
        self.assertEqual(set(asset), {"Manufacturer", "Model", "PartNumber", "SerialNumber"})
        self.assertNotIn("xyz.openbmc_project.Inventory.Decorator.Asset", self.optical)
        # ASIC and optical sensors use different threshold values
        expected = (
            (asic, 110.0, 105.0),
            (self.optical["Exposes"][0], 100.0, 95.0),
        )
        for sensor, critical, non_critical in expected:
            self.assertEqual(sensor["Thresholds"], [
                {"Direction": "greater than", "Name": "upper critical", "Severity": 1, "Value": critical},
                {"Direction": "greater than", "Name": "upper non critical", "Severity": 0, "Value": non_critical},
            ])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--config-dir", type=Path, default=SensorConfigTests.config_dir)
    args = parser.parse_args()
    SensorConfigTests.config_dir = args.config_dir
    unittest.main(argv=[__file__], verbosity=2)
