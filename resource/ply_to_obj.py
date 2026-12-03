"""Convert one PLY file to a triangulated OBJ file."""

import argparse
import math
from pathlib import Path
import struct
import sys
import tempfile


TYPES = {
    "char": "b", "uchar": "B", "short": "h", "ushort": "H",
    "int": "i", "uint": "I", "float": "f", "double": "d",
    "int8": "b", "uint8": "B", "int16": "h", "uint16": "H",
    "int32": "i", "uint32": "I", "float32": "f", "float64": "d",
}
ENDIAN = {"ascii": "", "binary_little_endian": "<", "binary_big_endian": ">"}


def read_header(stream):
    if stream.readline().strip() != b"ply":
        raise ValueError("Missing PLY signature")
    encoding = None
    elements = []
    info = {}
    for line in stream:
        fields = line.split()
        if not fields or fields[0] == b"comment":
            continue
        keyword, *args = [field.decode("ascii") for field in fields]
        if keyword == "end_header":
            if encoding is None:
                raise ValueError("Missing PLY format")
            return ENDIAN[encoding], elements, info
        if keyword == "format" and len(args) == 2 and args[1] == "1.0":
            encoding = args[0]
            if encoding not in ENDIAN:
                raise ValueError(f"Unsupported PLY format: {encoding}")
        elif keyword == "obj_info":
            if len(args) >= 2:
                info[args[0]] = args[1]
        elif keyword == "element" and len(args) == 2:
            count = int(args[1])
            if count < 0:
                raise ValueError("Negative PLY element count")
            elements.append((args[0], count, []))
        elif keyword == "property" and elements:
            if len(args) == 2:
                prop = (args[1], None, TYPES[args[0]])
            elif len(args) == 4 and args[0] == "list" and TYPES[args[1]] not in "fd":
                prop = (args[3], TYPES[args[1]], TYPES[args[2]])
            else:
                raise ValueError(f"Invalid property: {' '.join(args)}")
            elements[-1][2].append(prop)
        else:
            raise ValueError(f"Invalid PLY header directive: {keyword}")
    raise ValueError("Missing end_header")


def read_records(stream, count, properties, endian):
    if not properties and count:
        raise ValueError("PLY element has no properties")
    if not endian:
        converters = [(size is not None, float if code in "fd" else int)
                      for _, size, code in properties]
        for _ in range(count):
            tokens = stream.readline().split()
            row = []
            pos = 0
            for is_list, convert in converters:
                if is_list:
                    length = int(tokens[pos])
                    pos += 1
                    if length < 0 or pos + length > len(tokens):
                        raise ValueError("Invalid ASCII PLY list length")
                    row.append(tuple(map(convert, tokens[pos:pos + length])))
                    pos += length
                else:
                    row.append(convert(tokens[pos]))
                    pos += 1
            if pos != len(tokens):
                raise ValueError("Unexpected values in ASCII PLY record")
            yield row
    elif all(size is None for _, size, _ in properties):
        layout = struct.Struct(endian + "".join(code for _, _, code in properties))
        for start in range(0, count, 8192):
            size = min(count - start, 8192) * layout.size
            block = stream.read(size)
            if len(block) != size:
                raise ValueError("Truncated binary PLY record")
            yield from layout.iter_unpack(block)
    else:
        layouts = [(struct.Struct(endian + size) if size else None,
                    struct.Struct(endian + code), code) for _, size, code in properties]
        for _ in range(count):
            row = []
            for length_format, item, code in layouts:
                if length_format is None:
                    row.append(item.unpack(stream.read(item.size))[0])
                else:
                    length = length_format.unpack(stream.read(length_format.size))[0]
                    if length < 0:
                        raise ValueError("Negative binary PLY list length")
                    row.append(struct.unpack(endian + str(length) + code, stream.read(length * item.size)))
            yield row


def read_geometry(stream):
    endian, elements, info = read_header(stream)
    points = []
    faces = []
    grid = []
    dimensions = None
    vertex_format = "v {} {} {}\n"
    for name, count, properties in elements:
        if not count:
            continue
        records = read_records(stream, count, properties, endian)
        slots = {prop[0]: i for i, prop in enumerate(properties)}
        if name == "vertex":
            x, y, z = (slots[axis] for axis in "xyz")
            codes = [properties[i][2] if properties[i][1] is None else None for i in (x, y, z)]
            if None in codes:
                raise ValueError("Expected scalar XYZ positions")
            vertex_format = "v " + " ".join("{:.9g}" if code == "f" else "{}" for code in codes) + "\n"
            points = [(row[x], row[y], row[z]) for row in records]
        elif name in ("face", "range_grid"):
            slot = slots.get("vertex_indices", slots.get("vertex_index"))
            if slot is None or properties[slot][1] is None or properties[slot][2] in "fd":
                raise ValueError(f"Missing integer vertex index list in {name}")
            if name == "face":
                faces = [tuple(row[slot]) for row in records]
            else:
                cols, rows = int(info["num_cols"]), int(info["num_rows"])
                if cols < 1 or rows < 1 or cols * rows != count:
                    raise ValueError("range_grid dimensions do not match its element count")
                dimensions = cols, rows
                for row in records:
                    indices = row[slot]
                    if len(indices) > 1:
                        raise ValueError("Multiple samples per range_grid cell are unsupported")
                    grid.append(indices[0] if indices else -1)
        else:
            for _ in records:
                pass
    if not points or any(not all(map(math.isfinite, point)) for point in points):
        raise ValueError("Expected nonempty, finite XYZ positions")
    if any(len(face) < 3 for face in faces):
        raise ValueError("Face has fewer than three vertices")
    if any(i < 0 or i >= len(points) for face in faces for i in face):
        raise ValueError("Face vertex index out of bounds")
    if any(i < -1 or i >= len(points) for i in grid):
        raise ValueError("range_grid vertex index out of bounds")
    return points, faces, grid, dimensions, vertex_format


def grid_triangles(points, grid, cols, rows):
    for row in range(rows - 1):
        offset = row * cols
        for i in range(offset, offset + cols - 1):
            a, b, c, d = grid[i], grid[i + 1], grid[i + cols + 1], grid[i + cols]
            valid = (a >= 0) + (b >= 0) + (c >= 0) + (d >= 0)
            if valid == 4:
                if math.dist(points[a], points[c]) <= math.dist(points[b], points[d]):
                    yield a, b, c
                    yield a, c, d
                else:
                    yield a, b, d
                    yield b, c, d
            elif valid == 3:
                yield tuple(v for v in (a, b, c, d) if v >= 0)


def convert_ply(source, destination):
    with source.open("rb") as stream:
        points, faces, grid, dimensions, vertex_format = read_geometry(stream)
    if faces:
        # Triangle fan preserves winding; polygon faces are expected to be convex.
        triangles = ((f[0], f[i], f[i + 1]) for f in faces for i in range(1, len(f) - 1))
    elif dimensions:
        triangles = grid_triangles(points, grid, *dimensions)
    else:
        triangles = iter(())

    face_count = 0
    temp_path = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", newline="\n",
                                         dir=destination.parent, suffix=".tmp", delete=False) as obj:
            temp_path = Path(obj.name)
            obj.write("# Converted from PLY geometry\n")
            obj.writelines(vertex_format.format(*point) for point in points)
            for a, b, c in triangles:
                if a != b and b != c and a != c:
                    obj.write(f"f {a + 1} {b + 1} {c + 1}\n")
                    face_count += 1
        temp_path.replace(destination)
    finally:
        if temp_path is not None:
            temp_path.unlink(missing_ok=True)
    return len(points), face_count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="path to one input .ply file")
    parser.add_argument("-o", "--output", type=Path,
                        help="output .obj path (default: beside the input, with the same stem)")
    parser.add_argument("--overwrite", action="store_true", help="replace an existing output OBJ")
    args = parser.parse_args()

    source = args.input.absolute()
    if source.suffix.lower() != ".ply" or not source.is_file():
        parser.error(f"Input must be an existing .ply file: {source}")
    destination = args.output.absolute() if args.output else source.with_suffix(".obj")
    if destination.suffix.lower() != ".obj":
        parser.error(f"Output path must end in .obj: {destination}")
    if not args.overwrite and (destination.exists() or destination.is_symlink()):
        parser.error(f"Output already exists: {destination} (use --overwrite to replace)")

    try:
        destination.parent.mkdir(parents=True, exist_ok=True)
        vertices, triangles = convert_ply(source, destination)
    except (ValueError, IndexError, KeyError, OSError, struct.error) as exc:
        print(f"Conversion failed for {source}: {exc}", file=sys.stderr)
        return 1
    print(f"Wrote {destination} ({vertices:,} vertices, {triangles:,} triangles)")
    if triangles == 0:
        print("WARNING: No faces; OBJ contains vertex positions only.", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
