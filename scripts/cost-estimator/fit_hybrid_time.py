"""Fit the PEEK movement adjustment and compare matched ApiumSlicer cases."""

import argparse
import csv
import json
import math
from pathlib import Path
import statistics

from real_cost_benchmark import DIVERSITY_MANIFEST, diversity_cases, write_json


def load_rows(path):
    with path.open(newline="", encoding="utf-8") as file:
        rows = list(csv.DictReader(file))
    if not rows or any(row["status"] != "ok" for row in rows) or len({row["id"] for row in rows}) != len(rows):
        raise ValueError(f"{path}: expected complete, unique benchmark rows.")
    return rows


def samples(rows):
    result = []
    for row in rows:
        ratio = float(row["prior_time_s"]) / float(row["reference_time_s"])
        short, travel = (float(row[key]) for key in ("hybrid_short_exposure", "hybrid_travel_exposure"))
        if not math.isfinite(ratio) or ratio <= 0 or not (0 <= short <= 1 and 0 <= travel <= 1):
            raise ValueError(f"{row['id']}: cannot fit invalid time or motion values.")
        result.append((ratio - 1, (ratio * short, -ratio * travel)))
    return result


def fit(rows):
    data = samples(rows)
    # Pseudo-Huber loss (scale 10 percentage points) with an L2 penalty of 0.001.
    # The two signed features yield nonnegative fitted coefficients with bounded effects.
    coefficients = [0.0, 0.0]
    for _ in range(40):
        before = coefficients.copy()
        for index, upper in enumerate((1.5, 1.0)):
            low, high = 0.0, upper
            for _ in range(24):
                middle = (low + high) / 2
                coefficients[index] = middle
                derivative = 0.0
                for intercept, features in data:
                    error = intercept + features[0] * coefficients[0] + features[1] * coefficients[1]
                    derivative += features[index] * error / math.hypot(1, error / 0.1)
                if derivative / len(data) + 0.002 * middle > 0:
                    high = middle
                else:
                    low = middle
            coefficients[index] = (low + high) / 2
        if max(abs(a - b) for a, b in zip(before, coefficients, strict=True)) < 1e-7:
            break
    return [round(coefficient, 4) for coefficient in coefficients]


def corrected_time(row, coefficients):
    short, travel = coefficients
    change = short * float(row["hybrid_short_exposure"]) - travel * float(row["hybrid_travel_exposure"])
    return float(row["prior_time_s"]) * (1 + min(0.40, max(-0.25, change)))


def errors(estimated, reference):
    estimated, reference = list(estimated), list(reference)
    signed = [100 * (estimate / target - 1) for estimate, target in zip(estimated, reference, strict=True)]
    absolute = sorted(map(abs, signed))
    return {"cases": len(signed), "median_signed_pct": statistics.median(signed),
            "median_abs_pct": statistics.median(absolute), "p90_abs_pct": absolute[math.ceil(0.9 * len(signed)) - 1],
            "median_abs_seconds": statistics.median(abs(a - b) for a, b in zip(estimated, reference, strict=True))}


def fit_report(path):
    rows = [row for row in load_rows(path) if row["design"] == "paired"]
    manifest = json.loads(DIVERSITY_MANIFEST.read_text(encoding="utf-8"))
    models = [model for model in manifest if model["split"] == "calibration"]
    expected = {case["id"] for model in models for case in diversity_cases(model) if case["design"] == "paired"}
    if {row["id"] for row in rows} != expected or any(row["split"] != "calibration" for row in rows):
        raise ValueError("Fit requires all primary calibration cases and excludes holdout cases.")
    predicted, actual, prior = [], [], []
    for model in models:
        training = [row for row in rows if row["model"] != model["id"]]
        validation = [row for row in rows if row["model"] == model["id"]]
        coefficients = fit(training)
        predicted.extend(corrected_time(row, coefficients) for row in validation)
        actual.extend(float(row["reference_time_s"]) for row in validation)
        prior.extend(float(row["prior_time_s"]) for row in validation)
    short, travel = fit(rows)
    return {"training_cases": len(rows), "training_models": len(models),
            "coefficients": {"short_roads": short, "travel_gap_discount": travel},
            "leave_one_model_out": {"prior": errors(prior, actual), "hybrid": errors(predicted, actual)}}


def compare_report(baseline, candidate):
    original = {row["id"]: row for row in load_rows(baseline)}
    rows = load_rows(candidate)
    if original.keys() != {row["id"] for row in rows}:
        raise ValueError("Benchmark runs have different cases.")
    for row in rows:
        before = original[row["id"]]
        if any(before[key] != row[key] for key in ("reference_id", "split", "design", "size_class", "speed_mm_s")):
            raise ValueError(f"{row['id']}: reference provenance differs.")
        if any(not math.isclose(float(before[key]), float(row[key]), rel_tol=1e-12)
               for key in ("volume_mm3", "reference_volume_mm3", "reference_time_s")):
            raise ValueError(f"{row['id']}: matched reference or estimated volume differs.")
        if not math.isclose(float(before["time_s"]), float(row["prior_time_s"]), rel_tol=1e-12):
            raise ValueError(f"{row['id']}: reconstructed legacy time differs from the original viewer.")

    def compare(group):
        result = {}
        reference = [float(row["reference_time_s"]) for row in group]
        for label, estimates in (("prior", [original[row["id"]] for row in group]), ("hybrid", group)):
            result[label] = errors((float(row["time_s"]) for row in estimates), reference)
            result[label]["price_coverage_pct"] = 100 * statistics.mean(row["price_covered"] == "True" for row in estimates)
            result[label]["median_estimate_ms"] = statistics.median(float(row["estimate_ms"]) for row in estimates)
        return result

    primary = [row for row in rows if row["design"] == "paired"]
    groups = {f"{key}={value}": compare([row for row in primary if row[key] == value])
              for key in ("split", "size_class", "speed_mm_s", "model") for value in dict.fromkeys(row[key] for row in primary)}
    for size, speed in dict.fromkeys((row["size_class"], row["speed_mm_s"]) for row in primary):
        groups[f"size_class={size}/speed_mm_s={speed}"] = compare(
            [row for row in primary if row["size_class"] == size and row["speed_mm_s"] == speed])
    result = {"compared_cases": len(rows), "primary": compare(primary), "groups": groups}
    if diagnostics := [row for row in rows if row["design"] == "shell_infill"]:
        result["shell_infill"] = compare(diagnostics)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    training = modes.add_parser("fit")
    training.add_argument("--calibration", type=Path, required=True)
    compare = modes.add_parser("compare")
    compare.add_argument("--baseline", type=Path, required=True)
    compare.add_argument("--candidate", type=Path, required=True)
    for mode in (training, compare):
        mode.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = fit_report(args.calibration) if args.mode == "fit" else compare_report(args.baseline, args.candidate)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    write_json(args.output, result)
    print(json.dumps({key: value for key, value in result.items() if key != "groups"}, indent=2))
