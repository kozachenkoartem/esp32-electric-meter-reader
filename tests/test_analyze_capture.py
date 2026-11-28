"""Проверка, что равенство сумм не скрывает потери и дополнительные события."""

import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("analyze_capture", Path(__file__).resolve().parents[1] / "tools/analyze_capture.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class CaptureTest(unittest.TestCase):
    def test_wrong_measured_width_cannot_pass(self):
        results = []
        for rate in (1000, 5000, 10000, 15000, 18400, 20000):
            for width in (10000, 15000, 20000):
                row = dict(series=len(results) + 1, rate_mHz=rate, width_us=width,
                           generated=1000, received=1000, matched=1000, verdict="PASS")
                for key in ("missing", "extra", "overflows", "storage_overflows", "timestamp_errors", "timing_error", "counter_overflow", "dark_edges", "dark_pulses"):
                    row[key] = 0
                row["timing"] = dict(period_min_us=1000000000 // rate,
                                     period_max_us=1000000000 // rate + 1,
                                     width_min_us=40000, width_max_us=40000)
                results.append(row)
        text = "DARK_FINAL edges=0 pulses=0 duration_ms=2000\nMATRIX_DONE series=18"
        self.assertTrue(module.validate(results, text))

    def test_incomplete_matrix_cannot_pass(self):
        self.assertTrue(module.validate([], "MATRIX_DONE series=18"))

    def test_equal_totals_do_not_hide_missing_and_extra(self):
        text = "RESULT series=1 rate_mHz=20000 width_us=10000 generated=1000 received=1000 matched=999 missing=1 extra=1 verdict=PASS\n"
        results, _ = module.analyze(text)
        errors = module.validate(results, text)
        self.assertTrue(any("присутствуют ошибки" in e for e in errors))

    def test_sample_parse(self):
        text = "RESULT series=1 rate_mHz=20000 width_us=10000 generated=1000 received=1000 matched=1000 verdict=PASS\nEDGE,123,0,6,1,2800,1,30000,1\n"
        results, samples = module.analyze(text)
        self.assertEqual(results[0]["matched"], 1000)
        self.assertEqual(samples[0], [1, 123, 0, 6, 1, 2800, 1, 30000, 1])

    def test_histogram_last_bin(self):
        text = "RESULT series=1 rate_mHz=20000 width_us=10000\nHIST edges 0-1ms=3 >=50ms=999\n"
        results, _ = module.analyze(text)
        self.assertEqual(results[0]["histogram_edges"][">=50ms"], 999)


if __name__ == "__main__":
    unittest.main()
