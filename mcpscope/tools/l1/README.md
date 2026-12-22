# mcpscope/tools/l1 — loader transition tools (stage L1)

Not run on the device.

| file | what |
|---|---|
| `manifest.py` | the 10 paths of the transition write set, rollback (min/all), checksums; checks the built-in checksums against the L0 backup copy |
| `link.py` | channel to the loader (`request`), errors, file helpers, `DposLink` — adapter to `host/dposlib` |
| `loader_proto.py` | layout of LOADER_UPDATE / LOADER_UPDATE_STAT — taken from the L1-A loader code (not defined in the loader spec) |
| `installer.py` | `zap6`, `first` (first transition through launcher r7j; requires `--person-present`), `update` (LOADER_UPDATE) |
| `fake_loader.py` | fake loader, storages `MemStorage` and `DiskStorage` (disk model) |
| `restore.py` | rollback script through "USB connect"; does not mount the disk; `--battery N` — level in percent 0…100 from the device screen |
| `r7j_link.py`, `model_runs.py`, `run_l1c.py` | channel to the real `files.c` of r7j over the L0 disk model; enumeration of interruptions; tables in `mcpscope/ref/l1/c/` |
| `ldr_link.py`, `model_runs_l1a.py`, `run_l1c2.py` | channel to the real L1-A code (`LdrDisk`, read-only `mcpscope/loader/`), update runs, the real L1-A image |
| `tests/` | `.venv/bin/python -m pytest mcpscope/tools/l1/tests --basetemp ~/dpos-data/scratch/mcpscope/L1/pytest-c` (from the working-copy root) |

The disk image and file copies — `patch/build/rollback/20261121-L0-disk/` of the main tree (not in git); another location — `L1_L0_COPY`.
