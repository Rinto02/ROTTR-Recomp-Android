#!/usr/bin/env python3
import tempfile
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.check_stubs import audit_sources


class StubAuditTests(unittest.TestCase):
    def test_lists_exported_stubs_and_ignores_real_bodies(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "runtime" / "src" / "fixture.cpp"
            source.parent.mkdir(parents=True)
            source.write_text(
                """
                extern "C" uint64_t host_Unsupported(uint64_t) {
                    rottrUnimplemented("fixture.dll", "Unsupported");
                    return 0;
                }
                extern "C" uint64_t host_Zero(uint64_t) { return 0; }
                extern "C" uint64_t host_Implemented(uint64_t value) {
                    return value ? 1 : 0;
                }
                extern "C" uint64_t host_Duplicate(uint64_t) { return 1; }
                extern "C" uint64_t host_Duplicate(uint64_t) { return 2; }
                HostModule fixture = {
                    {"Unsupported", reinterpret_cast<uint64_t>(&host_Unsupported)},
                    {"Zero", reinterpret_cast<uint64_t>(&host_Zero)},
                    {"Implemented", reinterpret_cast<uint64_t>(&host_Implemented)},
                    {"Duplicate", reinterpret_cast<uint64_t>(&host_Duplicate)},
                    {"Missing", reinterpret_cast<uint64_t>(&host_Missing)}
                };
                """,
                encoding="utf-8",
            )

            findings = audit_sources(root)
            by_export = {finding[0]: finding[3] for finding in findings}
            self.assertIn("UNIMPL", by_export["Unsupported"])
            self.assertEqual(by_export["Zero"], "return 0 only")
            self.assertNotIn("Implemented", by_export)
            self.assertIn("multiple definitions", by_export["Duplicate"])
            self.assertEqual(by_export["Missing"], "missing definition")


if __name__ == "__main__":
    unittest.main()
