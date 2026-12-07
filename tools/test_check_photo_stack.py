"""Tests for photo application frame extraction and budgets."""
import unittest

from check_photo_stack import check_frames, parse_frames

DISASSEMBLY = """00000000 <(anonymous namespace)::worker_task(void*)>:
   0: 004136 entry a1, 64
00000000 <(anonymous namespace)::tick(lv_timer_t*)>:
   0: 004136 entry a1, 0x100
00000000 <_ZN12_GLOBAL__N_1L6submitENS_8job_kindE$constprop$0>:
   0: 004136 entry a1, 0x180
00000000 <photo_fetch_context(char const*)>:
   0: 004136 entry a1, 0x800
00000000 <photo_fetch_manifest(char const*)>:
   0: 004136 entry a1, 0x400
"""


class PhotoStackTest(unittest.TestCase):
    def test_parse_and_boundaries(self):
        frames = parse_frames(DISASSEMBLY)
        self.assertEqual(frames, {"worker": 64, "tick": 256, "submit": 384,
                                  "context": 2048, "manifest": 1024})
        self.assertEqual(check_frames(frames), 2112)
        frames["worker"] = 1024
        self.assertEqual(check_frames(frames), 3072)

    def test_optional_processing_frame_and_combined_budget(self):
        frames = parse_frames(DISASSEMBLY + "00000000 <(anonymous namespace)::process_photo_job()>:\n  0: entry a1, 512\n")
        self.assertEqual(frames["processing"], 512)
        self.assertEqual(check_frames(frames), 2624)
        frames["worker"] = 512
        self.assertEqual(check_frames(frames), 3072)
        frames["worker"] += 1
        with self.assertRaisesRegex(ValueError, "Worker plus processing"):
            check_frames(frames)
        frames["processing"] = 1025
        with self.assertRaisesRegex(ValueError, "processing frame"):
            check_frames(frames)

    def test_missing_and_exceeded(self):
        frames = parse_frames(DISASSEMBLY)
        del frames["submit"]
        with self.assertRaisesRegex(ValueError, "submit"):
            check_frames(frames)
        frames["submit"] = 1025
        with self.assertRaisesRegex(ValueError, "submit frame"):
            check_frames(frames)

    def test_duplicate_clones_use_largest(self):
        frames = parse_frames(DISASSEMBLY + "00000000 <(anonymous namespace)::tick(lv_timer_t*)>:\n  0: entry a1, 0x500\n00000000 <(anonymous namespace)::worker_task(void*)>:\n  0: entry a1, 128\n")
        self.assertEqual(frames["tick"], 1280)
        self.assertEqual(frames["worker"], 128)
        with self.assertRaisesRegex(ValueError, "tick frame"):
            check_frames(frames)


if __name__ == "__main__":
    unittest.main()
