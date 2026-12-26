# Release build of the ESP32-C5 module firmware (T8 task A6)

Model M8 of the T8 specification, §5. Two gates before an image may be
published; both run on the PC only and never talk to a module.

## 1. Two builds, four sha256, release record

```
python3 mcpscope/tools/release/build_release.py --commit <commit> --work <new empty dir> --out <new release dir>
```

- Source: `git archive <commit> mcpscope/esp`, unpacked into two different directories. The working copy is not read.
- Refused (exit 2): a file `secrets.h`, the text `SECRET_` anywhere in `mcpscope/esp`, a reference to `secrets.h` in
  `main/`, `CMakeLists.txt`, `*.sh`, `*.cmake`; no committed `dependencies.lock`; ESP-IDF other than v5.5.6; changed
  tracked files or submodules in the ESP-IDF tree; untracked files there that a build could read; any archived file
  changed by the build or any new file beside `build_c5/`, `managed_components/`, `sdkconfig.c5`.
- One fixed command in an emptied environment (`PATH=/usr/local/bin:/usr/bin:/bin`, `HOME`, then `export.sh`):
  `idf.py -B build_c5 -D SDKCONFIG=sdkconfig.c5 -D IDF_TARGET=esp32c5 -D UPD_WIFI_APPLY=1 build`
  (same as `./build.sh c5`; `UPD_WIFI_APPLY=1` is a project decision of 2026-12-25).
- The sha256 of `dposesp.bin`, `bootloader.bin`, `partition-table.bin`, `ota_data_initial.bin` of the two builds are
  compared. Any difference: exit 1, nothing is written to the release directory, both build directories are kept.
- Equal: the release directory gets the four files, `SHA256SUMS` and `release.json` (commit, sha256 and sizes, ESP-IDF
  version and commit, compiler, CMake, Ninja, Python, mdns version and component hash, sha256 of
  `dependencies.lock`, the command).
- `--rehearsal` tries the procedure on a commit that still has compiled-in secrets. It writes only
  `REHEARSAL-release.json` and copies no image. It does not waive the lock, the ESP-IDF checks or the comparison.
- A build failure is exit 3; the logs are `<work>/build-a.log` and `<work>/build-b.log`.

## 2. Search for the owner's passwords

```
python3 mcpscope/tools/release/scan_secrets.py --values-file <private file> [--header <private secrets.h>] \
    --build-dir <work>/a/mcpscope/esp/build_c5 --release-dir <release dir> --record <release dir>/release.json
```

- `--values-file`: one value per line, taken exactly. `--header`: the string values of `SECRET_AP_PASS` and
  `SECRET_ADMIN_PASS` (other names with `--define`). The paths are given by the person who runs the script; the
  script has no default path and prints no value, only `value N: hit` / `value N: no hit`, the file and the form.
- Searched: `dposesp.bin`, `dposesp.elf`, `dposesp.map`, `bootloader/bootloader.bin` of the build directory and every
  file of the release directory (zip, gzip and tar are opened; file names are searched too).
- Forms, each value separately: ASCII; UTF-16 LE and BE; hex text in any letter case (plain, spaced, colons, `0x..`
  lists); base64 of `admin:<value>`; the value inside a longer base64 text at each of the three alignments; standard
  and URL-safe alphabets.
- Refused (exit 2), never skipped: an empty value, a value shorter than 8 bytes, no values, a missing file of the
  list above, an empty release directory, an ELF with compressed sections, an archive that cannot be opened.
- Exit 1 on any hit. On a full clean search `--record` adds `secret_scan` (number of values, sha256 of every searched
  file, sha256 of the scanner) to the release record.

Not covered: a value that was encrypted, hashed or compressed by something other than zip, gzip, tar. The strong
proof is the reproduction (part 1): the image holds nothing that is not in the public commit.

## Tests

```
python3 -m pytest mcpscope/tools/release/tests -q -p no:cacheprovider --basetemp <scratch dir>
```

The build tests use a stand-in `idf.py`; they test the gate, not the compiler.
