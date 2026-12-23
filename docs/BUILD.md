# HOTD2-NX v1.1.0 build instructions

Supported game: **Dreamcast USA v1.001 only**. Supply your own legally obtained game files. No original game data or generated game translation is included.

## Host translator

Use a native host C++20 compiler, CMake 3.24+, Ninja and Python 3.9+. On Windows use a native compiler environment (not the Switch cross compiler). From the repository root:

```sh
cmake -S dream-recomp -B build-host -G Ninja -DDREAM_RENDERER=OFF -DDREAM_BUILD_TESTS=OFF -DDREAM_WERROR=OFF
cmake --build build-host --target dream-translate --parallel 3
```

The executable is normally under `build-host/translator/` (with `.exe` on Windows).

## Private translation

Extract your own supported disc using a suitable Dreamcast extraction tool. The bundled `dcdisc` tool supports GDI extraction (`python -m dcdisc extract IMAGE OUTDIR` after installing `dream-recomp/tools/dcdisc` with pip). Place the extracted, plain `1ST_READ.BIN`, `boss-0.bin` through `boss-5.bin`, and `prg-0.bin` and `prg-1.bin` together in a private directory. Preserve the exact names. The script verifies the boot binary SHA-1; overlay hashes are not independently verified.

```sh
python tools/prepare_game.py --translator /path/to/dream-translate --data /path/to/extracted --output /path/to/new-private-workspace
```

The output directory must not exist and must be outside the repository. The script uses the verified overlay flags, 3,000,000-character splitting threshold and native memory optimization. Do not commit its output.

## Switch build

Use devkitPro with devkitA64, Switch CMake toolchain, Ninja, libnx and Switch portlibs providing EGL/GLESv2 and Mesa dependencies. In devkitPro MSYS2 use POSIX paths such as `/d/...`.

```sh
cmake -S . -B build-switch -G Ninja -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" -DHOTD2_FAST_GENERATED_DIR=/path/to/new-private-workspace/generated-fast-v3 -DCMAKE_BUILD_TYPE=Release
cmake --build build-switch --parallel 3
```

The intended NRO is `build-switch/fresh/hotd2.nro`. This package uses the default icon rather than redistributing the original artwork.

## Verification and limitations

The recovered translation stages matched 48/48, 50/50 and 50/50 reference files after newline normalization. The staged source compiled and linked `hotd2_fresh.elf` using devkitA64 GCC 16.1.0. The new wrapper, host build from this archive, default-icon packaging and NRO runtime have not been independently tested. This is not a claim of byte-identical release reproduction.

## Attribution and distribution

Dream Recomp upstream: https://github.com/phobos665/dream-recomp (base commit `51ca2766d2ebeae9caacda4e305eacb88cf64013`, with local modifications). Preserve upstream GPLv2 and bundled dependency notices. The included synthetic test fixtures are described by upstream test sources. Review provenance and applicable licenses before publishing. In particular, generated translations of proprietary game code and GPL corresponding-source obligations for distributed binaries require separate review; this package alone does not establish compliance or permission to distribute the existing NRO.
