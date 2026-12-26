# esptool-js 0.8.0 (Espressif) — third-party code

The browser page `web/esp/index.html` talks to the ESP32-C5 through this library. It is Espressif's JavaScript
implementation of esptool, used here unchanged. The page loads it from this folder, never from another site, and
refuses to start it if its sha256 is not the one below.

Project rule for third-party code: source, version, licence and checksum are recorded here.

- Source: the npm package `esptool-js` 0.8.0, published by Espressif from https://github.com/espressif/esptool-js
  (tag `v0.8.0`, commit `cac765294bda42cdd534fd80c48770b6896f29e0`):
  https://registry.npmjs.org/esptool-js/-/esptool-js-0.8.0.tgz, downloaded 2026-12-26; archive sha256
  `ee96f3a35bd8ac47e10cd8789c4060174c191620caa79a59694ffb456fa3c762`, npm integrity
  `sha512-y6hEAzwBgL4rdIoo1/SNQ08t9PrgjsziDkiPLZyKUK9cJHs6PUct8VHupNBt+mAaRk7DE49C7lyNORS91od4aQ==`.
  The archive and its unpacked contents are kept outside git.
- Documentation read: the package's `README.md` ("How to Use") and https://espressif.github.io/esptool-js/docs/.
- Taken: `bundle.js`, the single-file build for browsers that Espressif ships in the package, and `LICENSE`.
  Not taken: `lib/` (the unbundled build for Node and bundlers) and `README.md`.
- `bundle.js` contains three packages that Espressif built into it. Their versions are the ones pinned in
  `package-lock.json` of the tag `v0.8.0`; the text of the ESP32-C5 stub in `bundle.js` was compared with
  `stubs/esp32c5.json` of `esp-flasher-stub` 1.5.0 and is identical.

| File here | From | sha256 |
|---|---|---|
| `bundle.js` | `package/bundle.js`, unmodified | `63ad69922748e250fda9b1949609a96179c5bf6ede150988cfd5e6c3230bb852` |
| `LICENSE` | `package/LICENSE`, unmodified | `1c25f29242785d63e9adb0be7fdc137551dfbbc0756b622fcd26d9cd7de3a4f3` |
| `LICENSE-pako.txt` | `pako` 2.1.0, `package/LICENSE` | `a04665b3b2de56c66730c1f720f528175739e4104f79073614aa611da1e85539` |
| `LICENSE-atob-lite.md` | `atob-lite` 2.0.0, `package/LICENSE.md` | `435a6722c786b0a56fbe7387028f1d9d3f3a2d0fb615bb8fee118727c3f59b7b` |
| `LICENSE-esp-flasher-stub-MIT.txt` | `esp-flasher-stub` 1.5.0, `package/LICENSE-MIT` | `de9c9e7b2f939f909b27eea39630893885604c8cde7de4a822b53cb37d0036a0` |
| `LICENSE-esp-flasher-stub-APACHE.txt` | `esp-flasher-stub` 1.5.0, `package/LICENSE-APACHE` | `3caf7db4e38f3b3a5e6eb3d7004473188e03f2e18129a0da6289a02c012d7277` |

| Part of `bundle.js` | Version | Licence | Source |
|---|---|---|---|
| esptool-js | 0.8.0 | Apache-2.0 (`LICENSE`) | https://github.com/espressif/esptool-js |
| pako (compression) | 2.1.0 | MIT and Zlib (`LICENSE-pako.txt`) | https://github.com/nodeca/pako, archive sha256 `49fedc8866b4abfc8e71dc7fe75ad4ef1ff1ac9601b0642cff88ee5bf2338709` |
| atob-lite | 2.0.0 | MIT (`LICENSE-atob-lite.md`) | https://github.com/hughsk/atob-lite, archive sha256 `c4b3fb3c6d9bf906c7dce92c6306951a01ebe09ded5a871bf2e0b326443abc5a` |
| esp-flasher-stub (the helper programs the library loads into the chip's memory for the write) | 1.5.0 | Apache-2.0 or MIT, at your choice (`LICENSE-esp-flasher-stub-*.txt`) | https://github.com/espressif/esp-flasher-stub, archive sha256 `28727df78e1eb611057a5d5fa52e6d5c549fc39fcd9f28505a695c46c468a88a` |

- How the page uses it: `Transport`, `ESPLoader.detectChip`, `runStub`, `detectFlashSize`, `writeFlash` with
  `flashMode`, `flashFreq` and `flashSize` set to `keep` (the files are written unchanged), `after("hard_reset")`. The
  library compares the MD5 of each written area with the one the chip computes.
- To update: download the new package from the same place, replace `bundle.js` and the licences, record the new
  values here and in `THIRD_PARTY.md`, run `python3 tools/mk_esp_site.py` (it writes the new sha256 into the page)
  and the tests of the page, `host/tests/test_web_esp_page.py`.
