#!/usr/bin/env python3
"""Compare the viewer estimator with offline ApiumSlicer output."""

import argparse
import configparser
from concurrent.futures import ThreadPoolExecutor
import csv
import itertools
import math
from pathlib import Path
import re
import statistics
import subprocess
import real_cost_benchmark


PRINT_SPEEDS = (15, 50, 150)
MATERIALS = ("PLA", "PETG", "PEEK", "PEEK-CFR", "PEEK-GFR")
HOLDOUT = {"slot_plate", "annular_spacer", "ribbed_foot", "offset_bridge"}
METRICS = (
    "mass_low", "mass", "mass_high", "time_low", "time", "time_high",
    "cold_ms", "warm_ms", "volume", "part_volume", "support_volume", "approximate",
)


def blocks(*boxes):
    """Triangulate the outer surface of a union of axis-aligned boxes."""
    axes = [sorted({box[i + offset] for box in boxes for offset in (0, 3)}) for i in range(3)]
    cells = set()
    for cell in itertools.product(*(range(len(axis) - 1) for axis in axes)):
        middle = [(axis[i] + axis[i + 1]) / 2 for axis, i in zip(axes, cell)]
        if any(all(box[i] < p < box[i + 3] for i, p in enumerate(middle)) for box in boxes):
            cells.add(cell)
    for cell in sorted(cells):
        for axis in range(3):
            u, v = (axis + 1) % 3, (axis + 2) % 3
            for direction in (-1, 1):
                neighbor = list(cell)
                neighbor[axis] += direction
                if tuple(neighbor) in cells:
                    continue
                face = []
                for du, dv in ((0, 0), (1, 0), (1, 1), (0, 1)):
                    at = list(cell)
                    at[axis] += direction > 0
                    at[u] += du
                    at[v] += dv
                    face.append(tuple(values[i] for values, i in zip(axes, at)))
                if direction < 0:
                    face.reverse()
                yield face[0], face[1], face[2]
                yield face[0], face[2], face[3]


def ring(radius, hole, height, segments=96):
    def at(r, i, z):
        angle = math.tau * (i % segments) / segments
        return (r * math.cos(angle), r * math.sin(angle), z)

    for i in range(segments):
        bottom, next_bottom = at(radius, i, 0), at(radius, i + 1, 0)
        top, next_top = at(radius, i, height), at(radius, i + 1, height)
        yield bottom, next_bottom, next_top
        yield bottom, next_top, top
        if not hole:
            yield (0, 0, height), top, next_top
            yield (0, 0, 0), next_bottom, bottom
            continue
        inner_bottom, next_inner_bottom = at(hole, i, 0), at(hole, i + 1, 0)
        inner_top, next_inner_top = at(hole, i, height), at(hole, i + 1, height)
        yield inner_bottom, next_inner_top, next_inner_bottom
        yield inner_bottom, inner_top, next_inner_top
        yield top, next_top, next_inner_top
        yield top, next_inner_top, inner_top
        yield bottom, next_inner_bottom, next_bottom
        yield bottom, inner_bottom, next_inner_bottom


def models():
    return {
        "cube": blocks((0, 0, 0, 20, 20, 20)),
        "bar": blocks((0, 0, 0, 60, 12, 14)),
        "small_plate": blocks((0, 0, 0, 24, 18, 2.4)),
        "tall_column": blocks((0, 0, 0, 12, 12, 58)),
        "thin_plate": blocks((0, 0, 0, 32, 0.9, 20)),
        "cylinder": ring(16, 0, 24),
        "tube": ring(15, 12, 28),
        "narrow_tube": ring(11, 10.1, 19),
        "stairs": blocks((0, 0, 0, 40, 20, 4), (0, 0, 4, 28, 20, 10), (0, 0, 10, 14, 20, 18)),
        "tee": blocks((0, 7, 0, 26, 13, 14), (0, 0, 14, 26, 20, 19)),
        "bridge": blocks((0, 0, 0, 6, 12, 12), (25, 0, 0, 31, 12, 12), (0, 0, 12, 31, 12, 17)),
        "two_columns": blocks((0, 0, 0, 9, 12, 28), (21, 0, 0, 33, 17, 40)),
        "wide_plate": blocks((0, 0, 0, 75, 35, 3.2)),
        "offset_ring": ring(19, 13, 19),
        "thin_ribs": blocks((0, 0, 0, 28, 18, 2), (3, 0, 2, 4, 18, 19), (17, 0, 2, 18.4, 18, 12)),
        "offset_canopy": blocks((0, 0, 0, 12, 18, 25), (0, 0, 25, 35, 18, 30)),
        "slot_plate": blocks((0, 0, 0, 64, 10, 4), (0, 26, 0, 64, 36, 4),
                             (0, 10, 0, 12, 26, 4), (48, 10, 0, 64, 26, 4)),
        "annular_spacer": ring(16, 11, 34),
        "ribbed_foot": blocks((0, 0, 0, 33, 22, 3), (0, 3, 3, 33, 4.1, 15),
                              (0, 17, 3, 33, 18.5, 23), (0, 4.1, 3, 3, 17, 10)),
        "offset_bridge": blocks((0, 1, 0, 7, 16, 19), (27, 1, 0, 37, 16, 19),
                                (0, 0, 19, 44, 18, 23)),
    }


def write_stl(path, triangles):
    with path.open("w", encoding="ascii") as file:
        file.write("solid reference\n")
        for origin, second, third in triangles:
            a = tuple(y - x for x, y in zip(origin, second))
            b = tuple(y - x for x, y in zip(origin, third))
            normal = tuple(a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3]
                           for i in range(3))
            length = math.hypot(*normal)
            file.write("  facet normal {} {} {}\n    outer loop\n".format(*(v / length for v in normal)))
            for point in (origin, second, third):
                file.write("      vertex {:.8g} {:.8g} {:.8g}\n".format(*point))
            file.write("    endloop\n  endfacet\n")
        file.write("endsolid reference\n")


def parse_reference(gcode):
    matches = {}
    with gcode.open(encoding="utf-8", errors="replace") as file:
        for line in file:
            if line.startswith("; filament used [g] ="):
                matches["reference_mass"] = sum(float(x) for x in line.split("=")[1].split(","))
            if line.startswith("; estimated printing time (normal mode) ="):
                units = {"d": 86400, "h": 3600, "m": 60, "s": 1}
                matches["reference_time"] = sum(int(n) * units[u] for n, u in re.findall(r"(\d+)\s*([dhms])", line))
    if not all(matches.get(field, 0) > 0 for field in ("reference_mass", "reference_time")):
        raise ValueError(f"No usable material/time metadata in {gcode}")
    return matches


def reference_config(profiles, case):
    nozzle, height, shells, infill, support, speed, material = case
    low_temperature = material < 2
    print_profile = f"P400 {'LowTemp' if low_temperature else 'HighTemp'} Medium"
    nominal = PRINT_SPEEDS[speed]
    width = f"{nozzle * 1.12:.6g}"
    widths = ("", "first_layer_", "external_perimeter_", "perimeter_", "infill_", "solid_infill_",
              "top_infill_", "support_material_")
    # These overrides synchronize the user inputs and remove startup, brim and skirt material.
    # The printer and material presets retain their independent acceleration, flow and cooling limits.
    nozzle_profile = max(0.2, nozzle)
    config = {}
    for kind, name in (("printer", f"Apium P400 T0 ({nozzle_profile:.1f} mm nozzle)"),
                       ("print", print_profile), ("filament", f"Apium {MATERIALS[material]} (Glass)")):
        config.update(profiles[f"{kind}:*common*"])
        config.update(profiles[f"{kind}:{name}"])
    config.pop("inherits", None)
    config.update({
        "nozzle_diameter": nozzle, "layer_height": height, "first_layer_height": height,
        "min_layer_height": 0.001, "max_layer_height": 0.8 * nozzle, "perimeters": shells,
        "top_solid_layers": shells, "bottom_solid_layers": shells, "fill_density": f"{infill}%",
        "fill_pattern": "rectilinear" if infill == 100 else "grid",
        "support_material": support, "support_material_auto": 1, "support_material_threshold": 55,
        "support_material_spacing": 2, "binary_gcode": 0, "skirts": 0, "brim_width": 0,
        "start_gcode": "", "end_gcode": "", "before_layer_gcode": "", "layer_gcode": "",
        "min_top_shell_thickness": 0, "min_bottom_shell_thickness": 0,
        "top_solid_min_thickness": 0, "bottom_solid_min_thickness": 0,
        "automatic_extrusion_widths": 0, "max_print_speed": nominal, "first_layer_speed": min(25, nominal),
        "infill_speed": nominal, "perimeter_speed": nominal, "external_perimeter_speed": "85%",
        "solid_infill_speed": "85%", "top_solid_infill_speed": "65%", "support_material_speed": nominal,
        "use_relative_layer_heights": 0, "use_relative_min_max_layer_heights": 0,
        "infill_every_layers": 1, "automatic_infill_combination": 0,
        "gcode_label_objects": 0, "enable_purge_line": 0,
    })
    config.update({prefix + "extrusion_width": width for prefix in widths})
    return config


def slice_reference(slicer, profiles, folder, model, case):
    filename = folder / "reference.gcode"
    datadir = folder / "slicer"
    datadir.mkdir(exist_ok=True)
    config = reference_config(profiles, case)
    overrides = folder / "overrides.ini"
    overrides.write_text("\n".join(f"{key} = {value}" for key, value in config.items()) + "\n", encoding="utf-8")
    command = [str(slicer), "--datadir", str(datadir), "--config-compatibility=enable_silent", "--load", str(overrides),
               "--export-gcode", "--output", str(filename), str(model)]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=150)
    if result.returncode or not filename.is_file():
        raise RuntimeError(f"Slicing {folder.name} failed (exit {result.returncode}):\n{result.stdout}\n{result.stderr}")
    return filename


def evaluate(args, item):
    name, variant, model, case = item
    folder = args.output / f"{name}-{variant}"
    folder.mkdir(exist_ok=True)
    filename = folder / "reference.gcode"
    if not args.reuse_references or not filename.is_file():
        filename = slice_reference(args.slicer, args.profiles, folder, model, case)
    expected = parse_reference(filename)
    result = subprocess.run([str(args.estimator), "--reference", str(model), *map(str, case)],
                            check=True, capture_output=True, text=True, timeout=30)
    row = dict(zip(METRICS, map(float, result.stdout.split()), strict=True))
    row.update(expected)
    row.update(dict(zip(("nozzle", "height", "shells", "infill", "support", "speed", "material"), case, strict=True)))
    row.update(model=name, variant=variant, holdout=int(name in HOLDOUT))
    return row


def summarize(label, rows):
    mass_errors = [abs(row["mass"] / row["reference_mass"] - 1) for row in rows]
    time_errors = [abs(row["time"] / row["reference_time"] - 1) for row in rows]
    covered = []
    for row in rows:
        def cost(mass, time):
            return mass / 1000 * (35 if row["material"] < 2 else 660) + time / 3600 * 8
        expected = cost(row["reference_mass"], row["reference_time"])
        covered.append(cost(row["mass_low"], row["time_low"]) <= expected <= cost(row["mass_high"], row["time_high"]))
    print(f"{label} ({len(rows)}): median mass error {statistics.median(mass_errors):.1%}, "
          f"median time error {statistics.median(time_errors):.1%}, price coverage {statistics.mean(covered):.1%}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--slicer", type=Path)
    parser.add_argument("--estimator", type=Path, required=True)
    parser.add_argument("--profile-bundle", type=Path, help="Defaults to resources/profiles/Apium.ini beside the slicer.")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--split", choices=("all", "calibration", "holdout"), default="all")
    parser.add_argument("--model", action="append", help="Run only the named geometry. Repeat to select more.")
    parser.add_argument("--reuse-references", action="store_true", help="Reuse G-code generated with this script.")
    real_cost_benchmark.add_arguments(parser)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive.")
    if args.suite in ("real", "diversity"):
        if args.phase in ("pilot", "references") and not args.slicer:
            parser.error("--slicer is required to generate references.")
        if args.slicer and not args.slicer.is_file():
            parser.error(f"Slicer executable not found: {args.slicer}")
        return real_cost_benchmark.run(args, reference_config)
    if not args.slicer:
        parser.error("--slicer is required for the synthetic suite.")
    args.slicer, args.estimator, args.output = (p.resolve() for p in (args.slicer, args.estimator, args.output))
    args.profiles = configparser.ConfigParser(interpolation=None)
    profile_bundle = args.profile_bundle or args.slicer.parent / "resources/profiles/Apium.ini"
    with profile_bundle.open(encoding="utf-8-sig") as file:
        args.profiles.read_file(file)
    args.output.mkdir(parents=True, exist_ok=True)
    jobs = []
    for i, (name, triangles) in enumerate(models().items()):
        if args.model and name not in args.model:
            continue
        if args.split != "all" and (name in HOLDOUT) != (args.split == "holdout"):
            continue
        model = args.output / f"{name}.stl"
        write_stl(model, triangles)
        support = int(name in {"tee", "bridge", "offset_canopy", "offset_bridge"})
        cases = [
            (0.4, 0.2, 2, 20, support, 1, 0),
            ((0.1, 0.4, 0.8, 1.0)[i % 4], (0.05, 0.2, 0.4, 0.5)[i % 4],
             1 + i % 3, (10, 40, 100, 25)[i % 4], support, (i + 1) % 3, i % len(MATERIALS)),
            (0.6, 0.3, 3, 25 if i % 3 == 0 else 0, 0, 2, (i + 1) % len(MATERIALS)),
        ]
        if name == "annular_spacer":
            cases[1] = (0.2, 0.1, *cases[1][2:])
        jobs.extend((name, variant, model, case) for variant, case in enumerate(cases))
    if not jobs:
        parser.error("Select an existing geometry.")
    rows = []
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        for row in executor.map(lambda item: evaluate(args, item), jobs):
            rows.append(row)
            print(f"{row['model']}-{row['variant']}: {row['reference_mass']:.2f} g, "
                  f"{row['reference_time']:.0f} s", flush=True)
    with (args.output / "comparison.csv").open("w", newline="", encoding="utf-8") as file:
        writer = csv.DictWriter(file, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    for label, holdout in (("Calibration", 0), ("Holdout", 1)):
        group = [row for row in rows if row["holdout"] == holdout]
        if group:
            summarize(label, group)


if __name__ == "__main__":
    raise SystemExit(main())
