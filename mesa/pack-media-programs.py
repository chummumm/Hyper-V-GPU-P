"""Pack locally built Mesa CLC programs and constants as a C++ header."""
from pathlib import Path
import argparse
import re


def hex_bytes(data):
    return ",".join(f"0x{byte:02x}" for byte in data)


def generate(program_dir):
    blobs = {}
    table = []
    for path in sorted(program_dir.glob("*.dxil")):
        if not re.fullmatch(r"[0-9a-f]{64}", path.stem):
            raise ValueError("Expected a BLAKE3 source hash for " + path.name)
        binary = path.read_bytes()
        constants = path.with_suffix(".constants").read_bytes()
        if binary[:4] != b"DXBC" or len(constants) != 108:
            raise ValueError("Unexpected program format for " + path.name)
        symbol = blobs.setdefault(binary, f"media_code_{len(blobs)}")
        table.append('  {"%s", %s, sizeof(%s), {%s}},' %
                     (path.stem, symbol, symbol, hex_bytes(constants)))
    if not table:
        raise ValueError("No .dxil programs found")
    yield "// Local Mesa CLC programs. Keep generated headers in the build tree."
    for binary, symbol in blobs.items():
        yield f"alignas(16) static const unsigned char {symbol}[] = {{{hex_bytes(binary)}}};"
    yield "static const struct video_program media_programs[] = {"
    yield from table
    yield "};"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program_directory", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_text("\n".join(generate(args.program_directory)) + "\n")
