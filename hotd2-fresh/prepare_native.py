"""Prepare a private Switch-specific copy of the statically translated game."""

import argparse
from pathlib import Path
import re


def prepare(source: Path, destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    access = re.compile(r"\bm\.(read|write)(8|16|32|64)\(")
    total = 0
    for original in sorted(source.glob("hotd2*")):
        if original.suffix not in (".cpp", ".hpp"):
            continue
        content = original.read_text(encoding="utf-8")
        if original.suffix == ".cpp":
            content, replacements = access.subn(
                lambda match: f"native_{match[1]}<std::uint{match[2]}_t>(m, ", content
            )
            if replacements:
                content = '#include "native_memory.hpp"\n' + content
                total += replacements
        output = destination / original.name
        if not output.exists() or output.read_text(encoding="utf-8") != content:
            output.write_text(content, encoding="utf-8")
    if total == 0:
        raise RuntimeError("No translated memory accesses found")
    print(f"Prepared {total} direct memory accesses in {destination}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    arguments = parser.parse_args()
    prepare(arguments.source, arguments.destination)
