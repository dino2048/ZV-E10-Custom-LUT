import unittest

from analyze_frames import reports


def row(marker, *words):
    return marker + "".join(f"{value & 0xffffffff:08x}" for value in words) + "\n"


class TraceTest(unittest.TestCase):
    def test_wait_and_render(self):
        log = "old ZL_FRAME\n" + row("#", 1, 4, 4, 15, 43000, 1, 4, 0, 10)
        # The first pause is outside the callback. The second occurs during drawing.
        for time, gap, draw, cpu, flags in [(0, 33000, 3000, 0, 3),
                                            (90000, 90000, 3000, 6000, 3),
                                            (123000, 33000, 58000, 32000, 3),
                                            (380000, 257000, 3000, 40000, 2)]:
            log += row("@", time, gap, 200, 800, draw, 1000, draw+2000, flags << 24, cpu)
        result, = reports(log)
        self.assertEqual(result["held_intervals"], 2)
        self.assertEqual(result["held_submit_gap"]["mean"], 89)
        a, b = result["slow"]
        self.assertEqual(a["unmeasured_between_callbacks"], 85)
        self.assertEqual(a["entry_to_entry_cpu"], 6)
        self.assertEqual(b["gap"], 88)
        self.assertEqual(b["render"], 58)

    def test_wrap_failure_and_missing_cpu(self):
        log = row("#", 1, 3, 3, 12, 0, 1, 2, 1, 7)
        for entry, flags in [(-33000, 3), (0, 5), (33000, 3)]:
            log += row("@", entry, 33000, 100, 900, 2000, 2000, 5000, flags << 24, -1)
        result, = reports(log)
        slow, = result["slow"]
        self.assertEqual(slow["failed_blits"], 1)
        self.assertEqual(slow["gap"], 66)
        self.assertIsNone(slow["entry_to_entry_cpu"])

    def test_coalesced_and_angle_wrap(self):
        log = row("#", 1, 4, 4, 10, 0, 1, 3, 0, 5)
        for entry, flags, angle in [(0, 3, -359000), (5000, 9, -359000),
                                    (60000, 3, -2000), (70000, 3, -3000)]:
            log += row("@", entry, 0, 0, 0, 0, 0, 4000, flags << 24 | (angle & 0xffffff), 0)
        result, = reports(log)
        self.assertEqual(result["held_coalesced"], 1)
        self.assertEqual(result["slow"][0]["coalesced"], 1)
        self.assertEqual(result["held_intervals"], 2)
        self.assertEqual(result["under_15"], 1)
        self.assertEqual(result["angle_step_sd_deg"], 1)

    def test_truncated(self):
        with self.assertRaises(ValueError):
            list(reports(row("#", 1, 2, 2, 10, 0, 1, 2, 0, 5)))


if __name__ == "__main__":
    unittest.main()
