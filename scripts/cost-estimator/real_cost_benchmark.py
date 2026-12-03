"""Reproducible ApiumSlicer reference runs for the five real print fixtures."""

import configparser
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
import itertools
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import time
import urllib.request

from benchmark_gcode_roles import read_motion_roles


MANIFEST = Path(__file__).with_name("cost-benchmark-models.json")
DIVERSITY_MANIFEST = Path(__file__).with_name("cost-benchmark-diversity-models.json")
PEEK = 2
SPEEDS = (15, 50, 150)
NOZZLES = (20, 40, 60)  # hundredths of a millimeter
LAYER_PCTS = (25, 50, 75)
PROFILES = ((2, 20), (4, 50), (6, 75))
PILOT = {
    (40, 50, 2, 20, False, 1),
    (20, 25, 6, 75, True, 0),
    (60, 75, 4, 50, True, 2),
}
BED = (400, 300, 300)
PEEK_DENSITY = 1.32
BASE_MOTION_MULTIPLIER = 1.10
LAYER_CHANGE_SECONDS = 0.35
EUR_PER_KG = 660
EUR_PER_HOUR = 8
CACHE_VERSION = 1
WINDOWS_EXIT_AFTER_EXPORT = {0xC0000008, 0xC0000409}
WIDTH_FIELDS = ("extrusion_width", "first_layer_extrusion_width", "external_perimeter_extrusion_width",
                "perimeter_extrusion_width", "infill_extrusion_width", "solid_infill_extrusion_width",
                "top_infill_extrusion_width", "support_material_extrusion_width")


def add_arguments(parser):
    parser.add_argument("--suite", choices=("synthetic", "real", "diversity"), default="synthetic")
    parser.add_argument("--phase", choices=("pilot", "references", "compare", "fit"), default="pilot",
                        help="Pilot slices 15 cases. References fills the cache. Compare and fit reuse it.")
    parser.add_argument("--label", choices=("baseline", "tuned", "hybrid"), default="baseline")
    parser.add_argument("--support", choices=("all", "off", "on"), default="all",
                        help="Restrict a real run to one support setting.")
    parser.add_argument("--nozzle", type=float, choices=(0.2, 0.4, 0.6),
                        help="Restrict a real run to one nozzle diameter in millimeters.")
    parser.add_argument("--layer-pct", type=int, choices=LAYER_PCTS,
                        help="Restrict a real run to one relative layer height.")
    parser.add_argument("--slicer-threads", type=int, default=2)
    parser.add_argument("--timeout", type=int, default=600, help="Seconds allowed per real slicer case.")


def file_hash(path):
    sha256 = hashlib.sha256()
    with path.open("rb") as file:
        while chunk := file.read(256 * 1024):
            sha256.update(chunk)
    return sha256.hexdigest()


def digest(values):
    return hashlib.sha256(json.dumps(values, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def write_json(path, value):
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as file:
        temporary = Path(file.name)
        json.dump(value, file, indent=2, allow_nan=False)
        file.write("\n")
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def download_model(model, folder):
    path = folder / (model["id"] + ".stl")
    if path.is_file() and file_hash(path) == model["sha256"]:
        return path
    with tempfile.NamedTemporaryFile(dir=folder, delete=False) as file:
        temporary = Path(file.name)
    try:
        with urllib.request.urlopen(model["download"], timeout=60) as response, temporary.open("wb") as file:
            while data := response.read(64 * 1024):
                file.write(data)
        if file_hash(temporary) != model["sha256"]:
            raise ValueError(f"{model['id']}: download does not match the pinned SHA-256.")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)
    return path


def model_cases(model, pilot=False):
    for nozzle, pct, (shells, infill), support, speed in itertools.product(
            NOZZLES, LAYER_PCTS, PROFILES, (False, True), range(len(SPEEDS))):
        if pilot and (nozzle, pct, shells, infill, support, speed) not in PILOT:
            continue
        yield case_record(model, nozzle, pct, shells, infill, support, speed)


def case_record(model, nozzle, pct, shells, infill, support, speed):
    return {
        "id": f"{model}-n{nozzle}-h{pct}-s{shells}-i{infill}-u{int(support)}-v{SPEEDS[speed]}",
        "model": model, "nozzle": nozzle / 100, "height_pct": pct, "height": nozzle * pct / 10000,
        "shells": shells, "infill": infill, "support": support, "speed": speed,
        "speed_mm_s": SPEEDS[speed], "material": PEEK,
    }


def diversity_cases(model, pilot=False):
    seen = set()
    offset = model["matrix_offset"]
    for (i, nozzle), (j, pct) in itertools.product(enumerate(NOZZLES), enumerate(LAYER_PCTS)):
        if pilot and (nozzle, pct) != (40, 50):
            continue
        speed = (i + j + offset) % 3
        shells, infill = PROFILES[(i + 2 * j + offset) % 3]
        for support in (False, True):
            case = case_record(model["id"], nozzle, pct, shells, infill, support, speed)
            seen.add(case["id"])
            yield dict(case, design="paired", size_class=model["size_class"])
    if model.get("shell_infill_diagnostic") and not pilot:
        for shells, infill in itertools.product((2, 4, 6), (20, 50, 75)):
            case = case_record(model["id"], 40, 50, shells, infill, False, 1)
            if case["id"] in seen:
                raise ValueError(f"{model['id']}: diagnostic setting already exists in the paired matrix.")
            yield dict(case, design="shell_infill", size_class=model["size_class"])


def estimator_batch(estimator, path, cases):
    command = [str(estimator), "--reference-batch", str(path)]
    result = subprocess.run(command, input=json.dumps(cases) + "\n", capture_output=True,
                            text=True, timeout=120)
    if result.returncode:
        raise RuntimeError(f"{path.name}: estimator exit {result.returncode}. {result.stderr.strip()}")
    reply = json.loads(result.stdout)
    if any(size <= 0 or size > limit for size, limit in zip(reply["size_mm"], BED, strict=True)):
        raise ValueError(f"{path.name}: dimensions {reply['size_mm']} exceed the P400 build volume.")
    if {row["id"] for row in reply["cases"]} != {case["id"] for case in cases}:
        raise ValueError(f"{path.name}: estimator returned different cases from those requested.")
    return reply


def numeric_setting(value):
    return float(value.rstrip("%"))


def reference_metadata(path, config):
    with path.open("rb") as file:
        file.seek(max(0, path.stat().st_size - 256 * 1024))
        lines = file.read().decode("utf-8", errors="replace").splitlines()
    if "; apiumslicer_config = end" not in lines:
        raise ValueError("G-code is missing the complete ApiumSlicer footer.")
    fields = {}
    for line in lines:
        if line.startswith("; "):
            key, separator, value = line[2:].partition(" = ")
            if separator:
                fields[key] = value.strip()
    floats = ("nozzle_diameter", "layer_height", "first_layer_height", "fill_density", "perimeters",
              "top_solid_layers", "bottom_solid_layers", "infill_speed", "perimeter_speed",
              "first_layer_speed", "support_material_speed", "filament_max_volumetric_speed")
    floats += WIDTH_FIELDS
    exact = ("support_material", "fill_pattern", "filament_type", "cooling", "enable_purge_line")
    if config.get("arc_fitting") == "disabled":
        exact += ("arc_fitting",)
    for key in floats + exact:
        actual = fields.get(key)
        expected = str(config[key])
        if actual is None or (not math.isclose(numeric_setting(actual), numeric_setting(expected), abs_tol=1e-6)
                              if key in floats else actual != expected):
            raise ValueError(f"G-code setting {key} is {actual!r}, expected {expected!r}.")
    filament_mm = float(fields["filament used [mm]"])
    diameter = float(fields["filament_diameter"])
    time_units = {"d": 86400, "h": 3600, "m": 60, "s": 1}
    duration = sum(int(value) * time_units[unit] for value, unit in
                   re.findall(r"(\d+)\s*([dhms])\b", fields["estimated printing time (normal mode)"]))
    volume = math.pi * (diameter / 2) ** 2 * filament_mm
    reported_volume = 1000 * float(fields["filament used [cm3]"])
    if not math.isfinite(volume) or not math.isfinite(reported_volume) or min(volume, duration, diameter) <= 0:
        raise ValueError("G-code has no usable positive volume and print time.")
    if abs(volume - reported_volume) > max(10, 0.005 * volume):
        raise ValueError(f"Filament length gives {volume:.2f} mm³ but the slicer reports {reported_volume:.2f} mm³.")
    return {
        "reference_filament_mm": filament_mm, "filament_diameter_mm": diameter,
        "reference_volume_mm3": volume, "reported_volume_mm3": reported_volume,
        "reference_time_s": duration,
        "effective_settings": {key: fields[key] for key in floats + exact},
    }


def read_record(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def cached_reference(path):
    data = read_record(path)
    if not data:
        return None
    if data.get("schema") != CACHE_VERSION or data.get("status") != "ok":
        return None
    return data


def completed_output(gcode, log, config, code):
    if code and ((code & 0xFFFFFFFF) not in WINDOWS_EXIT_AFTER_EXPORT
                 or "Slicing result exported to " not in log.read_text(encoding="utf-8", errors="replace")):
        raise ValueError(f"ApiumSlicer exit {code}")
    return {**reference_metadata(gcode, config), "slicer_exit_code": code, "status": "ok"}


def analyze_output(gcode, log, config, code, diagnostics):
    result = completed_output(gcode, log, config, code)
    if diagnostics:
        result["motion_roles"] = read_motion_roles(gcode, result["filament_diameter_mm"])
    return result


def slicer_case_config(profile_config, profiles, case):
    config = profile_config(profiles, (
        case["nozzle"], case["height"], case["shells"], case["infill"],
        int(case["support"]), case["speed"], case["material"],
    ))
    # These are the minimum and maximum from each P400 nozzle preset.
    config.update(min_layer_height=case["nozzle"] / 4, max_layer_height=case["nozzle"] * 3 / 4,
                  max_print_height=BED[2], raft_layers=0, gcode_flavor="klipper")
    if case["support"]:
        # A narrow support layer window in rc5 can produce negative flow at
        # 0.05 mm. Keep the fixture's nominal layers fixed and use the support
        # layer bounds from the existing calibration suite.
        config.update(min_layer_height=0.001, max_layer_height=0.8 * case["nozzle"])
    if "design" in case:
        config["arc_fitting"] = "disabled"
    return config


def reference_key(model, config, slicer_identity):
    return digest([CACHE_VERSION, model["sha256"], config, slicer_identity])


def slice_case(args, profile_config, slicer_identity, model, case):
    folder = args.output / "cases" / case["id"]
    folder.mkdir(parents=True, exist_ok=True)
    saved = folder / "reference.json"
    config = slicer_case_config(profile_config, args.profiles, case)
    record = {
        **case, "schema": CACHE_VERSION, "split": model["split"], "model_sha256": model["sha256"],
        "reference_id": reference_key(model, config, slicer_identity),
    }
    cached = read_record(saved)
    gcode = folder / "reference.gcode"
    log = folder / "slicer.log"
    diagnostics = "design" in case
    pilot = ((case["nozzle"], case["height_pct"], case["design"]) == (0.4, 50, "paired") if diagnostics else
             (round(case["nozzle"] * 100), case["height_pct"], case["shells"], case["infill"],
              case["support"], case["speed"]) in PILOT)
    if cached and cached.get("reference_id") == record["reference_id"]:
        if cached["status"] == "ok" and (not diagnostics or "motion_roles" in cached):
            return record["id"], cached, True
        old_exit = re.fullmatch(r"ApiumSlicer exit (-?\d+)", cached.get("error", ""))
        if old_exit and gcode.is_file():
            try:
                record.update(analyze_output(gcode, log, config, int(old_exit[1]), diagnostics))
            except (OSError, ValueError, KeyError):
                pass
            else:
                record["slice_wall_s"] = cached["slice_wall_s"]
                write_json(saved, record)
                if not pilot:
                    gcode.unlink()
                return record["id"], record, True

    ini = folder / "slicer.ini"
    ini.write_text("\n".join(f"{key} = {value}" for key, value in config.items()) + "\n", encoding="utf-8")
    datadir = folder / "slicer"
    datadir.mkdir(exist_ok=True)
    command = [str(args.slicer), "--datadir", str(datadir), "--threads", str(args.slicer_threads),
               "--config-compatibility=enable_silent", "--load", str(ini),
               "--export-gcode", "--output", str(gcode), str(model["path"])]
    start = time.monotonic()
    try:
        for attempt in range(2):
            gcode.unlink(missing_ok=True)
            with log.open("wb") as file:
                result = subprocess.run(command, stdout=file, stderr=subprocess.STDOUT, timeout=args.timeout)
            try:
                record.update(analyze_output(gcode, log, config, result.returncode, diagnostics))
                break
            except (OSError, ValueError, KeyError):
                if attempt or (result.returncode & 0xFFFFFFFF) not in WINDOWS_EXIT_AFTER_EXPORT:
                    raise
        # Preserve the pilot G-code and leave failed output in place for diagnosis.
        if not pilot:
            gcode.unlink()
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        record.update(status="failed", error=str(error))
    record["slice_wall_s"] = round(time.monotonic() - start, 3)
    write_json(saved, record)
    return record["id"], record, False


def write_csv(path, rows):
    keys = list(dict.fromkeys(key for row in rows for key in row))
    with path.open("w", newline="", encoding="utf-8") as file:
        writer = csv.DictWriter(file, fieldnames=keys)
        writer.writeheader()
        writer.writerows(rows)


def price(volume, seconds):
    return volume * PEEK_DENSITY / 1e6 * EUR_PER_KG + seconds * EUR_PER_HOUR / 3600


def comparison_row(reference, estimate):
    row = {key: value for key, value in reference.items() if key != "effective_settings"}
    row.update(estimate)
    for metric, estimate_key, reference_key in (("volume", "volume_mm3", "reference_volume_mm3"),
                                                ("time", "time_s", "reference_time_s")):
        row[metric + "_error_pct"] = 100 * (estimate[estimate_key] / reference[reference_key] - 1)
    row["reference_mass_g"] = reference["reference_volume_mm3"] * PEEK_DENSITY / 1000
    row["mass_g"] = estimate["volume_mm3"] * PEEK_DENSITY / 1000
    row["reference_cost_eur"] = price(reference["reference_volume_mm3"], reference["reference_time_s"])
    row["cost_low_eur"] = price(estimate["volume_low_mm3"], estimate["time_low_s"])
    row["cost_high_eur"] = price(estimate["volume_high_mm3"], estimate["time_high_s"])
    row["price_covered"] = row["cost_low_eur"] <= row["reference_cost_eur"] <= row["cost_high_eur"]
    row["price_span_pct"] = (row["cost_high_eur"] - row["cost_low_eur"]) / row["reference_cost_eur"] * 100
    return row


def metrics(rows):
    result = {"cases": len(rows)}
    for name in ("volume", "time"):
        errors = [row[name + "_error_pct"] for row in rows]
        absolute = sorted(map(abs, errors))
        result.update({
            name + "_median_abs_pct": statistics.median(absolute),
            name + "_p90_abs_pct": absolute[math.ceil(0.9 * len(absolute)) - 1],
            name + "_median_signed_pct": statistics.median(errors),
        })
    result["price_coverage_pct"] = 100 * statistics.mean(row["price_covered"] for row in rows)
    result["price_median_span_pct"] = statistics.median(row["price_span_pct"] for row in rows)
    return result


def summarize_rows(rows, columns=("split", "model", "nozzle", "height_pct", "shells", "support", "speed_mm_s")):
    result = {}
    for column in columns:
        for value in dict.fromkeys(row[column] for row in rows):
            group = [row for row in rows if row[column] == value]
            result[f"{column}={value}"] = metrics(group)
    return result


def absolute_errors(rows):
    return {
        "volume_median_abs_mm3": statistics.median(
            abs(row["volume_mm3"] - row["reference_volume_mm3"]) for row in rows),
        "mass_median_abs_g": statistics.median(abs(row["mass_g"] - row["reference_mass_g"]) for row in rows),
        "time_median_abs_s": statistics.median(abs(row["time_s"] - row["reference_time_s"]) for row in rows),
    }


def support_pairs(rows):
    pairs = {}
    for row in rows:
        key = tuple(row[name] for name in ("split", "model", "nozzle", "height_pct", "shells", "infill", "speed_mm_s"))
        pairs.setdefault(key, {})[row["support"]] = row
    output = []
    for key, pair in pairs.items():
        if not (True in pair and False in pair):
            continue
        off, on = pair[False], pair[True]
        row = dict(zip(("split", "model", "nozzle", "height_pct", "shells", "infill", "speed_mm_s"), key, strict=True))
        row.update({name + "_delta": on[name] - off[name] for name in
                    ("reference_volume_mm3", "volume_mm3", "reference_time_s", "time_s")})
        output.append(row)
    return output


def compare_to_baseline(baseline, matched):
    with baseline.open(encoding="utf-8", newline="") as file:
        rows = list(csv.DictReader(file))
    expected = {(row["id"], row["reference_id"]) for row in matched}
    if expected != {(row["id"], row.get("reference_id")) for row in rows if row["status"] == "ok"}:
        raise ValueError(f"{baseline.name} used a different set of references.")
    deltas = []
    for row in rows:
        if row["status"] != "ok":
            continue
        deltas.append({
            **row, "volume_error_pct": float(row["volume_error_pct"]),
            "time_error_pct": float(row["time_error_pct"]),
            "price_covered": row["price_covered"] == "True", "price_span_pct": float(row["price_span_pct"]),
        })
    changes = {}
    for split in {row["split"] for row in matched}:
        before = metrics([row for row in deltas if row["split"] == split])
        after = metrics([row for row in matched if row["split"] == split])
        material_change = after["volume_median_abs_pct"] - before["volume_median_abs_pct"]
        time_change = after["time_median_abs_pct"] - before["time_median_abs_pct"]
        changes[split] = {
            "baseline": before, "tuned": after, "volume_change_pp": material_change, "time_change_pp": time_change,
            "meets_targets": (after["volume_median_abs_pct"] <= 15 and after["time_median_abs_pct"] <= 25
                              and after["price_coverage_pct"] >= 80 and min(material_change, time_change) < 0
                              and max(material_change, time_change) <= 2),
        }
    return changes


def compare(args, models, cases_by_model):
    rows = []
    errors = 0
    geometries = {}
    motion_roles = []
    for model in models:
        references = []
        for case in cases_by_model[model["id"]]:
            reference = cached_reference(args.output / "cases" / case["id"] / "reference.json")
            if not reference or reference.get("model_sha256") != model["sha256"]:
                errors += 1
                rows.append({**case, "split": model["split"], "status": "missing_reference"})
            else:
                roles = reference.pop("motion_roles", {})
                for role, motion in roles.items():
                    motion_roles.append({**case, "split": model["split"], "role": role, **motion})
                if roles:
                    residual = sum(role["extruded_mm3"] for role in roles.values()) - reference["reference_volume_mm3"]
                    reference.update(
                        role_volume_residual_mm3=residual,
                        role_volume_matches_reference=abs(residual) <= max(1.0, 0.005 * reference["reference_volume_mm3"]),
                        reference_support_roles_mm3=sum(
                            roles[role]["extruded_mm3"]
                            for role in ("Support material", "Support material interface") if role in roles),
                        reference_travel_feedrate_s=roles.get("Travel", {}).get("feedrate_seconds", 0.0),
                    )
                references.append(reference)
        reference_ids = {reference["id"] for reference in references}
        reply = estimator_batch(args.estimator, model["path"],
                                [case for case in cases_by_model[model["id"]] if case["id"] in reference_ids])
        estimates = {row["id"]: row for row in reply.pop("cases")}
        geometries[model["id"]] = reply
        rows.extend(comparison_row(reference, estimates[reference["id"]]) for reference in references)
    tag = f"{args.label}-{args.split}" + ("-pilot" if args.phase == "pilot" else "")
    if args.support != "all":
        tag += "-support-" + args.support
    if args.nozzle is not None:
        tag += f"-nozzle-{args.nozzle}"
    if args.layer_pct is not None:
        tag += f"-layer-{args.layer_pct}"
    if args.model:
        tag += "-" + "-".join(sorted(args.model))
    write_csv(args.output / f"comparison-{tag}.csv", rows)
    matched = [row for row in rows if row["status"] == "ok"]
    primary = [row for row in matched if row.get("design", "paired") == "paired"]
    groups = summarize_rows(primary)
    pairs = support_pairs(primary)
    if pairs:
        write_csv(args.output / f"support-{tag}.csv", pairs)
    if motion_roles:
        write_csv(args.output / f"roles-{tag}.csv", motion_roles)
    result = {
        "estimator_sha256": file_hash(args.estimator), "expected": len(rows), "compared": len(matched),
        "missing_or_failed": errors, "groups": groups, "geometry": geometries,
    }
    if args.suite == "diversity":
        result["groups"].update(summarize_rows(primary, ("size_class",)))
        for key, group in result["groups"].items():
            column, value = key.split("=", 1)
            group.update(absolute_errors([row for row in primary if str(row[column]) == value]))
        result["paired_cases"] = len(primary)
        diagnostic = [row for row in matched if row["design"] == "shell_infill"]
        result["shell_infill_cases"] = len(diagnostic)
        result["shell_infill_groups"] = summarize_rows(diagnostic, ("shells", "infill", "model"))
        result["shell_infill_cells"] = {
            f"{shells}/{infill}%": metrics(group)
            for shells, infill in itertools.product((2, 4, 6), (20, 50, 75))
            if (group := [row for row in diagnostic if row["shells"] == shells and row["infill"] == infill])
        }
        result["role_reconciled_cases"] = sum(row.get("role_volume_matches_reference", False) for row in matched)
    baseline = args.output / f"comparison-baseline{tag.removeprefix('tuned')}.csv"
    if args.label == "tuned" and baseline.is_file() and not errors:
        result["baseline_comparison"] = compare_to_baseline(baseline, matched)
    write_json(args.output / f"summary-{tag}.json", result)
    for name, result in groups.items():
        if name.startswith(("split=", "model=", "size_class=")):
            print(f"{tag} {name} ({result['cases']}): "
                  f"volume {result['volume_median_abs_pct']:.2f}%, time {result['time_median_abs_pct']:.2f}%, "
                  f"price coverage {result['price_coverage_pct']:.2f}%")
    return errors


def fit_time(args, manifest):
    baseline = args.output / "comparison-baseline-calibration.csv"
    summary = json.loads((args.output / "summary-baseline-calibration.json").read_text(encoding="utf-8"))
    with baseline.open(encoding="utf-8", newline="") as file:
        rows = list(csv.DictReader(file))
    expected = {case["id"] for model in manifest if model["split"] == "calibration"
                for case in model_cases(model["id"])}
    if {row["id"] for row in rows if row["status"] == "ok" and row["split"] == "calibration"} != expected:
        raise ValueError("Fit requires all calibration cases from the baseline comparison.")
    samples = []
    for row in rows:
        layer = float(row["height"])
        speed = int(row["speed_mm_s"])
        geometry = summary["geometry"][row["model"]]
        layers = math.ceil(geometry["size_mm"][2] / layer - 1e-8)
        estimate, target = float(row["time_s"]), float(row["reference_time_s"])
        extrusion_seconds = (estimate - LAYER_CHANGE_SECONDS * layers) / BASE_MOTION_MULTIPLIER
        samples.append((row["model"], speed, estimate, target, extrusion_seconds))

    def footprint_group(model):
        return "enclosed_gap" if summary["geometry"][model]["enclosed_footprint_gap"] else "open"

    def fit(models):
        coefficients = {}
        for footprint in ("open", "enclosed_gap"):
            group = [model for model in models if footprint_group(model) == footprint]
            coefficients[footprint] = {
                speed: round(max(0, statistics.median(
                    statistics.median((target - estimate) / basis
                                      for model, pace, estimate, target, basis in samples
                                      if model == member and pace == speed)
                    for member in group)), 2) if group else 0
                for speed in SPEEDS
            }
        return coefficients

    models = sorted({sample[0] for sample in samples})
    folds = []
    for reserve in models:
        candidate = fit([model for model in models if model != reserve])[footprint_group(reserve)]
        errors = [(abs(estimate / target - 1), abs((estimate + candidate[speed] * basis) / target - 1))
                  for model, speed, estimate, target, basis in samples if model == reserve]
        folds.append({"model": reserve, "footprint": footprint_group(reserve),
                      "baseline_time_median_abs_pct": 100 * statistics.median(a for a, _ in errors),
                      "candidate_time_median_abs_pct": 100 * statistics.median(b for _, b in errors)})
    result = {"samples": len(samples), "baseline_estimator_sha256": summary["estimator_sha256"],
              "extra_motion_per_speed": fit(models), "leave_one_model_out": folds}
    write_json(args.output / "peek-time-fit.json", result)
    print(json.dumps(result, indent=2))
    return 0


def run(args, profile_config):
    if args.timeout < 1 or args.slicer_threads < 1:
        raise ValueError("Timeout and slicer threads must be positive.")
    args.output = args.output.resolve()
    args.estimator = args.estimator.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    diversity = args.suite == "diversity"
    manifest = json.loads((DIVERSITY_MANIFEST if diversity else MANIFEST).read_text(encoding="utf-8"))
    if args.phase == "fit":
        if diversity:
            raise ValueError("The diversity suite measures the current estimator and does not fit parameters.")
        return fit_time(args, manifest)
    models = [model for model in manifest if (args.split == "all" or model["split"] == args.split)
              and (not args.model or model["id"] in args.model)]
    if not models or set(args.model or ()) - {model["id"] for model in models}:
        raise ValueError("Select existing benchmark models in the requested split.")
    folder = args.output / "models"
    folder.mkdir(exist_ok=True)
    for model in models:
        model["path"] = download_model(model, folder)
    def cases(model):
        pilot = args.phase == "pilot"
        return diversity_cases(model, pilot) if diversity else model_cases(model["id"], pilot)

    cases_by_model = {model["id"]: [case for case in cases(model)
                                  if (args.support == "all" or case["support"] == (args.support == "on"))
                                  and (args.nozzle is None or case["nozzle"] == args.nozzle)
                                  and (args.layer_pct is None or case["height_pct"] == args.layer_pct)]
                      for model in models}
    if not any(cases_by_model.values()):
        raise ValueError("No benchmark cases match these filters.")
    if args.phase == "compare":
        return int(compare(args, models, cases_by_model) > 0)
    for model in models:
        size = estimator_batch(args.estimator, model["path"], [])["size_mm"]
        if diversity:
            low, high = model["size_band_mm"]
            if not low < max(size) <= high:
                raise ValueError(f"{model['id']}: model size {size} is outside its assigned size band.")
    args.slicer = args.slicer.resolve()
    profile_bundle = args.profile_bundle or args.slicer.parent / "resources/profiles/Apium.ini"
    args.profiles = configparser.ConfigParser(interpolation=None)
    with profile_bundle.open(encoding="utf-8-sig") as file:
        args.profiles.read_file(file)
    slicer_identity = {path.name: file_hash(path) for path in
                       (args.slicer, args.slicer.with_name("ApiumSlicer.dll"), profile_bundle) if path.is_file()}
    slicer_identity["threads"] = args.slicer_threads
    write_json(args.output / "reference-environment.json", slicer_identity)
    # Round-robin models so all geometries start contributing before a full sweep ends.
    jobs = [(model, case) for case_group in itertools.zip_longest(*(cases_by_model[m["id"]] for m in models))
            for model, case in zip(models, case_group, strict=True) if case is not None]
    errors = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        for i, (case_id, record, cached) in enumerate(executor.map(
                lambda job: slice_case(args, profile_config, slicer_identity, *job), jobs), 1):
            errors += record["status"] != "ok"
            if (i % 20 == 0 or i == len(jobs) or args.phase == "pilot" or record["status"] != "ok"):
                message = record.get("error", "cached" if cached else f"{record['slice_wall_s']:.2f} s")
                print(f"{i}/{len(jobs)} {case_id}: {record['status']} ({message})", flush=True)
    if args.phase == "pilot":
        errors += compare(args, models, cases_by_model)
    return int(errors > 0)
