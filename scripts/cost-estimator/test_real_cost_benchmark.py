import json
import math
from pathlib import Path
import tempfile
import unittest

import real_cost_benchmark as benchmark
from benchmark_gcode_roles import read_motion_roles


class RealCostBenchmarkTests(unittest.TestCase):
    def test_matrix_has_five_complete_models_and_three_pilot_cases_each(self):
        manifest = json.loads(benchmark.MANIFEST.read_text(encoding="utf-8"))
        cases = [case for model in manifest for case in benchmark.model_cases(model["id"])]
        pilot = [case for model in manifest for case in benchmark.model_cases(model["id"], pilot=True)]
        self.assertEqual(len({case["id"] for case in cases}), 810)
        self.assertEqual(len({case["id"] for case in pilot}), 15)
        self.assertEqual(sum(model["split"] == "holdout" for model in manifest), 2)
        self.assertEqual({(case["shells"], case["infill"]) for case in cases}, {(2, 20), (4, 50), (6, 75)})
        self.assertTrue(all(math.isclose(case["height"], case["nozzle"] * case["height_pct"] / 100)
                            for case in cases))

    def test_metadata_checks_completion_and_effective_settings(self):
        config = {
            "nozzle_diameter": 0.4, "layer_height": 0.2, "first_layer_height": 0.2, "fill_density": "20%",
            "perimeters": 2, "top_solid_layers": 2, "bottom_solid_layers": 2, "infill_speed": 50,
            "perimeter_speed": 50, "first_layer_speed": 25, "support_material_speed": 50,
            "filament_max_volumetric_speed": 8, "support_material": 0, "fill_pattern": "grid",
            "filament_type": "PEEK", "cooling": 0, "enable_purge_line": 0,
            **dict.fromkeys(benchmark.WIDTH_FIELDS, 0.448),
        }
        footer = "".join(f"; {key} = {value}\n" for key, value in config.items())
        metadata = ("; filament_diameter = 1.75\n; filament used [mm] = 1000\n"
                    "; filament used [cm3] = 2.41\n; estimated printing time (normal mode) = 1d 2h 3m 4s\n")
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "reference.gcode"
            log = Path(root) / "slicer.log"
            complete = footer + metadata + "; apiumslicer_config = end\n"
            path.write_text(complete, encoding="utf-8")
            log.write_text("Slicing result exported to reference.gcode\n", encoding="utf-8")
            parsed = benchmark.completed_output(path, log, config, 0xC0000409)
            self.assertEqual(parsed["reference_time_s"], 93784)
            self.assertAlmostEqual(parsed["reference_volume_mm3"], math.pi * 0.875 ** 2 * 1000)
            with self.assertRaisesRegex(ValueError, "support_material"):
                benchmark.reference_metadata(path, {**config, "support_material": 1})
            path.write_text(footer + metadata, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "complete ApiumSlicer footer"):
                benchmark.completed_output(path, log, config, 0xC0000409)
            path.write_text(complete, encoding="utf-8")
            log.write_text("Execution stopped before export.\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "ApiumSlicer exit"):
                benchmark.completed_output(path, log, config, 0xC0000409)

    def test_cost_conversion_uses_cubic_millimeters(self):
        self.assertAlmostEqual(benchmark.price(1000, 3600), 8 + 0.00132 * 660)

    def test_diversity_matrix_pairs_support_and_crosses_shells_with_infill(self):
        manifest = json.loads(benchmark.DIVERSITY_MANIFEST.read_text(encoding="utf-8"))
        cases = [case for model in manifest for case in benchmark.diversity_cases(model)]
        paired = [case for case in cases if case["design"] == "paired"]
        diagnostic = [case for case in cases if case["design"] == "shell_infill"]
        self.assertEqual(len({case["id"] for case in cases}), 324)
        self.assertEqual(len(paired), 288)
        self.assertEqual(len(diagnostic), 36)
        self.assertEqual(len([case for model in manifest for case in benchmark.diversity_cases(model, True)]), 32)
        for label in ("S", "M", "L", "XL"):
            group = [model for model in manifest if model["size_class"] == label]
            self.assertEqual(len(group), 4)
            self.assertEqual(sum(model["split"] == "holdout" for model in group), 1)
            self.assertEqual(sum(model["shell_infill_diagnostic"] for model in group), 1)
        fields = ("model", "nozzle", "height_pct", "shells", "infill", "speed")
        for state in (True, False):
            self.assertEqual(len({tuple(case[field] for field in fields) for case in paired
                                  if case["support"] == state}), 144)
        self.assertEqual({tuple(case[field] for field in fields) for case in paired if case["support"]},
                         {tuple(case[field] for field in fields) for case in paired if not case["support"]})

    def test_gcode_roles_exclude_retractions_and_travel_from_deposition(self):
        gcode = ("G90\nM82\nG92 E0\nG1 E-2 F120\nG92 E0\nG1 X5 F600\n"
                 "G1 E2 F120\n;TYPE:Support material\nG1 X15 E3 F600\n"
                 "M83\n;TYPE:Perimeter\nG1 X16 E0.5\n")
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "moves.gcode"
            path.write_text(gcode, encoding="utf-8")
            parts = read_motion_roles(path, 2)
        self.assertAlmostEqual(parts["Support material"]["extruded_mm3"], math.pi)
        self.assertAlmostEqual(parts["Support material"]["feedrate_seconds"], 1)
        self.assertAlmostEqual(parts["Perimeter"]["extruded_mm3"], math.pi / 2)
        self.assertEqual(parts["Perimeter"]["moves_under_2mm"], 1)
        self.assertEqual(parts["Travel"]["extruded_mm3"], 0)
        self.assertEqual(parts["Retraction / recovery"]["extruded_mm3"], 0)


if __name__ == "__main__":
    unittest.main()
