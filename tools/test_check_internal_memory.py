"""Tests for the ESP32 internal DRAM accounting and budget."""
import unittest
from pathlib import Path
import subprocess
import sys

from check_internal_memory import MIN_SAVING, check_budget, parse_sections

TABLE = """Sections:
Idx Name          Size      VMA       LMA       File off  Algn
  7 .dram0.dummy  00020000  3fc80000  3fc80000  00001000  2**0
  8 .dram0.data   000060d4  3fc9be00  3fc9be00  000a3e00  2**4
 10 .dram0.bss    0000ee18  3fca1ed8  3fca1ed8  000a9ed4  2**3
 11 .dram0.heap_start 00010000  3fcb0cf0  3fcb0cf0  001cdc94  2**0
 12 .flash.rodata 00100000  3c000020  3c000020  00001020  2**0
 13 .ext_ram.bss  00200000  3c000020  3c000020  00001020  2**0
"""


class InternalMemoryTest(unittest.TestCase):
    def test_exact_sections_only(self):
        sections = parse_sections(TABLE)
        self.assertEqual(sections, {".dram0.data": 24788, ".dram0.bss": 60952})
        self.assertEqual(check_budget(sections, 85740), 85740)

    def test_missing_or_duplicate_sections_rejected(self):
        with self.assertRaisesRegex(ValueError, "bss"):
            parse_sections(TABLE.replace(".dram0.bss ", ".ext_ram.bss "))
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            parse_sections(TABLE + " 12 .dram0.data 00000001 00000000\n")

    def test_missing_objdump_is_clean_error(self):
        script = Path(__file__).with_name("check_internal_memory.py")
        result = subprocess.run([sys.executable, str(script), "--max-bytes", "1",
                                 "--objdump", "/nonexistent/xtensa-objdump"],
                                text=True, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Internal DRAM check failed", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_budget_boundary(self):
        maximum = 85740 - MIN_SAVING
        sections = {".dram0.data": 24788, ".dram0.bss": maximum - 24788}
        self.assertEqual(check_budget(sections, maximum), maximum)
        sections[".dram0.bss"] += 1
        with self.assertRaisesRegex(ValueError, "exceeded"):
            check_budget(sections, maximum)


if __name__ == "__main__":
    unittest.main()
