# Witcher 3 Native

**The Witcher 3: Wild Hunt (GOG GOTY 1.31) running natively on Android** — static recompilation of the original x64 game into ARM64, no Winlator, no Box64, no emulator at run time. Sister project of [RA3-Native](https://github.com/blackorange-sketch/RA3-Native).

> [!IMPORTANT]
> **No game files are included.** This project contains only tools and a runtime. You need your own legally obtained copy of The Witcher 3.

Status: **research** — see [docs/PLAN.md](docs/PLAN.md) (Ukrainian).

## Tools

- `tools/lift64.cpp`, `tools/lift64_pe.cpp` — the x86-64 → C lifter (derived from RA3-Native's x86-32 lifter) and the driver that finds all functions of a PE32+ image, lifts them and reports coverage: `lift64_pe witcher3.exe [--emit-dir DIR] [--report FILE]`.
- `tests/run_tests64.py` — differential tests: every snippet runs natively on the x86-64 host and lifted, results compared (`CAPSTONE=<capstone dir> python3 tests/run_tests64.py`).

- `tools/pe_info.py <witcher3.exe>` — PE headers, sections, imports, function count.
- `tools/w3_census.py <witcher3.exe>` — instruction census over all functions from `.pdata` (scope of the lifter).

Both need `pip install pefile capstone`.

## License

GPL-3.0, see [LICENSE](LICENSE).

## Android

`android/` is the app: a launcher (pick the game folder) and the game activity (SDL2 hosts the surface, DXVK renders
through Vulkan). `.github/workflows/android.yml` lifts the game, builds SDL2 and DXVK for Android and the APK; the
result is the `nightly` pre-release. Log: `<game folder>/w3native/w3.log`.
