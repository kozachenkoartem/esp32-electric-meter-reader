"""Извлечение результатов и первых последовательных вспышек из журнала стенда."""

import argparse
import csv
import json
import re
from pathlib import Path

TIMING_TOLERANCE_US = 100


def analyze(text):
    results = []
    samples = []
    current = None
    for line in text.splitlines():
        if line.startswith("RESULT "):
            current = dict(re.findall(r"(\w+)=([^\s]+)", line))
            for key, value in current.items():
                if value.lstrip("-").isdigit():
                    current[key] = int(value)
            results.append(current)
        elif line.startswith("TIMING ") and current:
            current["timing"] = {k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)", line)}
        elif line.startswith("HIST ") and current:
            parts = line.split()
            current["histogram_" + parts[1]] = {k: int(v) for k, v in (p.rsplit("=", 1) for p in parts[2:])}
        elif line.startswith("EDGE,") and current:
            samples.append([current["series"], *[int(v) for v in line.split(",")[1:]]])
    return results, samples


def validate(results, text, expected_count=1000):
    expected = {(rate, width) for rate in (1000, 5000, 10000, 15000, 18400, 20000)
                for width in (10000, 15000, 20000)}
    actual = {(r["rate_mHz"], r["width_us"]) for r in results}
    errors = []
    if actual != expected or len(results) != len(expected):
        errors.append("Матрица частот/длительностей неполна или содержит дубликаты")
    for result in results:
        if result.get("verdict") != "PASS" or any(result.get(k) != expected_count for k in ("generated", "received", "matched")):
            errors.append(f"Серия {result.get('series')}: неверный результат или число импульсов")
        if any(result.get(k, -1) != 0 for k in ("missing", "extra", "overflows", "storage_overflows", "timestamp_errors", "timing_error", "counter_overflow", "dark_edges", "dark_pulses")):
            errors.append(f"Серия {result.get('series')}: присутствуют ошибки диагностики")
        timing = result.get("timing", {})
        nominal_period = 1000000000 / result["rate_mHz"]
        expected = {"period_min_us": nominal_period, "period_max_us": nominal_period,
                    "width_min_us": result["width_us"], "width_max_us": result["width_us"]}
        if any(key not in timing or abs(timing[key] - nominal) > TIMING_TOLERANCE_US
               for key, nominal in expected.items()):
            errors.append(f"Серия {result.get('series')}: фактический период/длительность вне допуска {TIMING_TOLERANCE_US} мкс")
    if "DARK_FINAL edges=0 pulses=0 duration_ms=2000" not in text or "MATRIX_DONE series=18" not in text:
        errors.append("Нет завершения матрицы или проверки темноты после последней серии")
    return errors


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--expected-count", type=int, default=1000)
    args = parser.parse_args()
    text = args.log.read_text(errors="replace")
    results, samples = analyze(text)
    errors = validate(results, text, args.expected_count)
    totals = {key: sum(r.get(key, 0) for r in results)
              for key in ("generated", "received", "matched", "missing", "extra", "falling", "rising", "rejected_falling", "duplicates")}
    histograms = {name: {key: sum(r.get(name, {}).get(key, 0) for r in results)
                         for key in results[0].get(name, {})}
                  for name in ("histogram_edges", "histogram_falling")} if results else {}
    summary = {"totals": totals, **histograms}
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "results.json").write_text(json.dumps({"results": results, "validation_errors": errors}, indent=2) + "\n")
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    with (args.output / "samples.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(("series", "t_us", "sampled_level", "edge_dt_us", "flash", "flash_dt_us", "previous_level", "level_duration_us", "accepted", "event_kind", "low_us", "high_us"))
        for sample in samples:
            _, _, level, _, _, _, previous, duration, _ = sample
            kind = ("RISING" if level else "FALLING") if level != previous else "REPEAT_LEVEL"
            writer.writerow([*sample, kind, duration if previous == 0 and level == 1 else "", duration if previous == 1 and level == 0 else ""])
    print(f"Серий: {len(results)}, образцов фронтов: {len(samples)}, ошибок: {len(errors)}")
    print(json.dumps(totals))
    for error in errors:
        print(error)
    raise SystemExit(bool(errors))


if __name__ == "__main__":
    main()
