"""Split privately generated C++ into smaller compilation units.

The recompiler emits a public entry and a static resume entry per guest
function. Make the resume entries externally linkable across these generated
units and place the unchanged function table in its own source file.
"""

from argparse import ArgumentParser
from pathlib import Path
import re


MARKER = re.compile(r"^// \w+: guest 0x[0-9a-f]+\.\.0x[0-9a-f]+$", re.MULTILINE)
RESUME = re.compile(r"^static void (\w+__resume\()", re.MULTILINE)


def split_unit(source: Path, output: Path, limit: int) -> None:
    text = source.read_text(encoding="utf-8")
    starts = [match.start() for match in MARKER.finditer(text)]
    registry_start = text.rfind("\nnamespace {\n")
    if not starts or registry_start <= starts[-1]:
        raise ValueError(f"Unexpected generated layout: {source}")

    prefix = RESUME.sub(r"void \1", text[:starts[0]])
    header = f"{source.stem}_declarations.hpp"
    (output / header).write_text("#pragma once\n" + prefix + "}\n", encoding="utf-8")

    declaration_include = f'#include "{header}"\nnamespace dream::gen {{\n'
    ends = starts[1:] + [registry_start]
    groups: list[list[str]] = [[]]
    characters = 0
    for start, end in zip(starts, ends):
        function = RESUME.sub(r"void \1", text[start:end])
        if groups[-1] and characters + len(function) > limit:
            groups.append([])
            characters = 0
        groups[-1].append(function)
        characters += len(function)

    for index, parts in enumerate(groups):
        target = output / f"{source.stem}_part_{index:03}.cpp"
        target.write_text(declaration_include + "".join(parts) + "\n}\n", encoding="utf-8")

    registry = text[registry_start:]
    (output / f"{source.stem}_registry.cpp").write_text(
        declaration_include + registry, encoding="utf-8"
    )
    print(f"{source.stem}: {len(starts)} functions in {len(groups)} code units")


def main() -> None:
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--limit", type=int, default=1_500_000)
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("source and output must be different directories")
    args.output.mkdir(parents=True, exist_ok=True)
    for source in sorted(args.source.glob("hotd2*.cpp")):
        # Generated output stays private, and each output directory represents
        # exactly one immutable recompiler run.
        split_unit(source, args.output, args.limit)


if __name__ == "__main__":
    main()
