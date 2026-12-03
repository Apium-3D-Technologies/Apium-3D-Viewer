"""Extract material and commanded moves from ApiumSlicer's text G-code."""

from collections import defaultdict
import math


def read_motion_roles(path, filament_diameter):
    """Measure linear moves and net deposition by role, excluding recovered retractions."""
    filament_area = math.pi * (filament_diameter / 2) ** 2
    totals = defaultdict(lambda: [0.0, 0.0, 0.0, 0, 0])
    position = {b"X": 0.0, b"Y": 0.0, b"Z": 0.0, b"E": 0.0}
    absolute_position = absolute_extrusion = True
    feedrate = retracted = 0.0
    role = "unlabeled"

    with path.open("rb") as file:
        for raw in file:
            if raw.startswith(b";TYPE:"):
                role = raw[6:].strip().decode("utf-8", errors="replace")
                continue
            if raw[:1] not in (b"G", b"M"):
                continue
            tokens = raw.partition(b";")[0].split()
            if not tokens:
                continue
            command = tokens[0]
            if command in (b"G90", b"G91"):
                absolute_position = command == b"G90"
            elif command in (b"M82", b"M83"):
                absolute_extrusion = command == b"M82"
            elif command in (b"G2", b"G3"):
                raise ValueError("The benchmark role analysis requires linear G-code. Arc fitting must be disabled.")
            elif command in (b"G0", b"G1", b"G92"):
                dx = dy = dz = extrusion = 0.0
                for param in tokens[1:]:
                    axis = param[:1]
                    if axis == b"F":
                        feedrate = float(param[1:]) / 60
                    elif axis in position:
                        value = float(param[1:])
                        previous = position[axis]
                        absolute = absolute_extrusion if axis == b"E" else absolute_position
                        position[axis] = value if absolute or command == b"G92" else previous + value
                        if command != b"G92":
                            delta = position[axis] - previous
                            if axis == b"X":
                                dx = delta
                            elif axis == b"Y":
                                dy = delta
                            elif axis == b"Z":
                                dz = delta
                            else:
                                extrusion = delta
                if command == b"G92":
                    continue
                recovered = min(retracted, max(0.0, extrusion))
                retracted += max(0.0, -extrusion) - recovered
                deposited = extrusion - recovered
                distance = math.sqrt(dx * dx + dy * dy + dz * dz)
                if distance > 0:
                    name = role if deposited > 1e-8 else "Travel"
                    length = distance
                elif abs(extrusion) > 1e-8:
                    name = "Stationary extrusion" if deposited > 1e-8 else "Retraction / recovery"
                    length = abs(extrusion)
                else:
                    continue
                result = totals[name]
                result[0] += max(0.0, deposited) * filament_area
                result[1] += distance
                if feedrate > 0:
                    result[2] += length / feedrate
                result[3] += 1
                result[4] += 0 < distance < 2

    return {
        role: dict(zip(("extruded_mm3", "motion_mm", "feedrate_seconds", "moves", "moves_under_2mm"), values,
                       strict=True))
        for role, values in sorted(totals.items())
    }
