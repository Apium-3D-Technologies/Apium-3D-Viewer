"""Compare diversity pilot G-code, the viewer and Klipper's motion estimate."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import json
import math
from pathlib import Path
import statistics
import subprocess

from real_cost_benchmark import (DIVERSITY_MANIFEST, cached_reference, diversity_cases,
                                 estimator_batch, file_hash, reference_metadata, write_csv, write_json)


def run_tool(executable, *args):
    result = subprocess.run([str(executable), *map(str, args)], capture_output=True,
                            text=True, timeout=180, encoding="utf-8", errors="replace")
    if result.returncode:
        raise RuntimeError(f"Klipper Estimator exited with {result.returncode}: {result.stderr.strip()}")
    return result.stdout.strip()


def proxy_limits(case_folders):
    """Use identical slicer machine settings and documented assumptions for missing firmware values."""
    axes = "xyze"
    keys = [f"machine_max_{kind}_{axis}" for kind in ("feedrate", "acceleration") for axis in axes]
    values = []
    for folder in case_folders:
        settings = dict(line.split(" = ", 1) for line in (folder / "slicer.ini").read_text(encoding="utf-8").splitlines()
                        if " = " in line)
        values.append({key: float(settings[key]) for key in keys})
    if not values or any(profile != values[0] for profile in values):
        raise ValueError("The pilot requires one shared slicer machine profile for the proxy.")
    profile = values[0]
    feedrate = [profile[f"machine_max_feedrate_{axis}"] for axis in axes]
    accel = [profile[f"machine_max_acceleration_{axis}"] for axis in axes]
    return {
        "max_velocity": max(feedrate[:2]), "max_acceleration": max(accel[:2]),
        "square_corner_velocity": 5.0, "minimum_cruise_ratio": 0.5, "instant_corner_velocity": 1.0,
        "move_checkers": [
            {"axis_limiter": {"axis": axis, "max_velocity": speed, "max_accel": acceleration}}
            for axis, speed, acceleration in zip(([1, 0, 0], [0, 1, 0], [0, 0, 1]), feedrate[:3], accel[:3], strict=True)
        ] + [{"extruder_limiter": {"max_velocity": feedrate[3], "max_accel": accel[3]}}],
    }


def viewer_limits(config):
    """Use conservative XY caps when estimating motion without known segment directions."""
    caps = [entry["axis_limiter"] for entry in config["move_checkers"] if "axis_limiter" in entry]
    xy = [entry for entry in caps if any(entry["axis"][:2])]
    z = [entry for entry in caps if entry["axis"][2]]
    acceleration = config["max_acceleration"]
    cruise_ratio = config.get("minimum_cruise_ratio")
    if cruise_ratio is None:
        accel_to_decel = config.get("max_accel_to_decel")
        cruise_ratio = 1 - min(acceleration, accel_to_decel if accel_to_decel is not None else acceleration / 2) / acceleration
    return {
        "xy_speed": min([config["max_velocity"], *(axis["max_velocity"] for axis in xy)]),
        "xy_acceleration": min([acceleration, *(axis["max_accel"] for axis in xy)]),
        "corner_speed": config["square_corner_velocity"], "minimum_cruise_ratio": cruise_ratio,
        "z_speed": min([config["max_velocity"], *(axis["max_velocity"] for axis in z)]),
    }


def klipper_timing(executable, config, gcode):
    report = json.loads(run_tool(executable, "--config_file", config, "estimate", "--format", "json",
                                "--omit-layer-times", "--omit-move-kinds", gcode))
    sequences = report["sequences"]
    totals = {f"klipper_{label}_s": sum(seq[key] for seq in sequences) for label, key in (
        ("time", "total_time"), ("deposition", "total_output_time"), ("travel", "total_travel_time"),
        ("z", "total_z_time"), ("extruder_only", "total_extrude_only_time"),
    )}
    totals.update({f"klipper_{part}_s": sum(seq["phase_times"][part] for seq in sequences)
                   for part in ("acceleration", "cruise", "deceleration")})
    if not math.isfinite(totals["klipper_time_s"]) or totals["klipper_time_s"] <= 0 or not sum(
            seq["num_moves"] for seq in sequences):
        raise ValueError(f"{gcode}: Klipper returned no usable motion estimate.")
    return totals


def read_job_times(path):
    jobs = {}
    if path:
        with path.open(newline="", encoding="utf-8-sig") as file:
            for row in csv.DictReader(file):
                checksum = row["gcode_sha256"].strip().lower()
                duration = float(row["print_duration_s"])
                if len(checksum) != 64 or any(c not in "0123456789abcdef" for c in checksum) or not (
                        math.isfinite(duration) and duration > 0):
                    raise ValueError("Each measured job needs a valid G-code SHA-256 and positive print duration.")
                jobs.setdefault(checksum, []).append(duration)
    return jobs


def differences(rows, value, reference):
    errors = [100 * (row[value] / row[reference] - 1) for row in rows if row.get(reference)]
    if not errors:
        return {"cases": 0}
    absolute = sorted(map(abs, errors))
    return {"cases": len(errors), "median_signed_pct": statistics.median(errors),
            "median_abs_pct": statistics.median(absolute), "p90_abs_pct": absolute[math.ceil(0.9 * len(errors)) - 1]}


def timing_comparisons(rows):
    return {f"{name}_vs_{target}": differences(rows, column, reference)
            for name, column in (("viewer", "time_s"), ("prototype", "motion_time_s"), ("klipper", "klipper_time_s"),
                                 ("slicer", "reference_time_s"))
            for target, reference in (("slicer", "reference_time_s"), ("klipper", "klipper_time_s"),
                                      ("measured", "measured_time_s")) if name != target}


def run(args):
    source, output = args.source.resolve(), args.output.resolve()
    manifest = json.loads(DIVERSITY_MANIFEST.read_text(encoding="utf-8"))
    cases = {model["id"]: list(diversity_cases(model, pilot=True)) for model in manifest}
    gcode = {case["id"]: source / "cases" / case["id"] / "reference.gcode"
             for model_cases in cases.values() for case in model_cases}
    references = {case_id: cached_reference(path.parent / "reference.json") for case_id, path in gcode.items()}
    for case_id, path in gcode.items():
        reference = references[case_id]
        if not path.is_file() or not reference:
            raise ValueError(f"{case_id}: both saved pilot G-code and validated slicer reference are required.")
        saved = reference_metadata(path, reference["effective_settings"])
        if any(saved[key] != reference[key] for key in ("reference_time_s", "reference_filament_mm")):
            raise ValueError(f"{case_id}: G-code footer differs from the cached reference.")
    output.mkdir(parents=True, exist_ok=True)
    executable = args.klipper.resolve()
    config = output / "resolved-klipper-config.json"
    if args.config:
        resolved = json.loads(run_tool(executable, "--config_file", args.config.resolve(), "dump-config"))
    else:
        resolved = proxy_limits(path.parent for path in gcode.values())
    write_json(config, resolved)
    motion_limits = viewer_limits(resolved)
    jobs = read_job_times(args.measured)

    rows = []
    for model in manifest:
        model_id = model["id"]
        model_path = source / "models" / (model_id + ".stl")
        if file_hash(model_path) != model["sha256"]:
            raise ValueError(f"{model_id}: STL differs from the benchmark manifest.")
        requests = [dict(case, motion_limits=motion_limits) for case in cases[model_id]]
        estimates = estimator_batch(args.viewer.resolve(), model_path, requests)["cases"]
        cases_by_id = {case["id"]: case for case in cases[model_id]}
        for estimate in estimates:
            case_id = estimate["id"]
            ref = references[case_id]
            if ref["model_sha256"] != model["sha256"]:
                raise ValueError(f"{case_id}: cached reference is for a different STL.")
            checksum = file_hash(gcode[case_id])
            measured = jobs.get(checksum, [])
            rows.append({**cases_by_id[case_id], "split": model["split"],
                         "gcode_sha256": checksum, "reference_time_s": ref["reference_time_s"],
                         "measured_jobs": len(measured), "measured_time_s": statistics.median(measured) if measured else None,
                         **{key: estimate[key] for key in ("time_s", "motion_time_s", "motion_deposition_s",
                                                          "motion_travel_s", "estimate_ms", "motion_estimate_ms")}})
    if jobs.keys() - {row["gcode_sha256"] for row in rows}:
        raise ValueError("The measured jobs contain a G-code SHA-256 outside this pilot.")

    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        reports = executor.map(lambda row: klipper_timing(executable, config, gcode[row["id"]]), rows)
        for row, report in zip(rows, reports, strict=True):
            row.update(report)
    for row in rows:
        for name, column, reference in (("klipper_vs_slicer", "klipper_time_s", "reference_time_s"),
                                        ("viewer_vs_klipper", "time_s", "klipper_time_s"),
                                        ("prototype_vs_klipper", "motion_time_s", "klipper_time_s")):
            row[name + "_pct"] = 100 * (row[column] / row[reference] - 1)
    write_csv(output / "comparison.csv", rows)

    summary = {"config_source": "provided_klipper_config" if args.config else "slicer_limits_proxy",
               "klipper_version": run_tool(executable, "--version"), "klipper_sha256": file_hash(executable),
               "config_sha256": file_hash(config), "viewer_sha256": file_hash(args.viewer),
               "prototype_limits": motion_limits, "cases": len(rows),
               "matched_measured_jobs": sum(row["measured_jobs"] for row in rows),
               "all": timing_comparisons(rows), "groups": {
                   f"{field}={value}": timing_comparisons([row for row in rows if row[field] == value])
                   for field in ("size_class", "split", "speed_mm_s", "support")
                   for value in dict.fromkeys(row[field] for row in rows)},
               "viewer_median_estimate_ms": statistics.median(row["estimate_ms"] for row in rows),
               "prototype_median_estimate_ms": statistics.median(row["motion_estimate_ms"] for row in rows)}
    write_json(output / "summary.json", summary)
    print(f"Compared {len(rows)} pilot cases with {summary['config_source']} and "
          f"{summary['matched_measured_jobs']} matching measured jobs.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "output", "klipper", "viewer"):
        parser.add_argument("--" + name, type=Path, required=True)
    profile = parser.add_mutually_exclusive_group(required=True)
    profile.add_argument("--config", type=Path, help="Klipper Estimator JSON config, e.g. from dump-config.")
    profile.add_argument("--slicer-limits-proxy", action="store_true", help="Use slicer axis limits and assumed corner settings.")
    parser.add_argument("--measured", type=Path, help="Completed jobs as gcode_sha256,print_duration_s CSV.")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive.")
    run(args)
