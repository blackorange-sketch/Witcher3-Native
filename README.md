# Witcher 3 Native

**The Witcher 3: Wild Hunt (GOG GOTY 1.31) running natively on Android** — static recompilation of the original x64 game into ARM64, no Winlator, no Box64, no emulator at run time. Sister project of [RA3-Native](https://github.com/blackorange-sketch/RA3-Native).

> [!IMPORTANT]
> **No game files are included.** This project contains only tools and a runtime. You need your own legally obtained copy of The Witcher 3.

Status: **research** — see [docs/PLAN.md](docs/PLAN.md) (Ukrainian).

## Tools

- `tools/pe_info.py <witcher3.exe>` — PE headers, sections, imports, function count.
- `tools/w3_census.py <witcher3.exe>` — instruction census over all functions from `.pdata` (scope of the lifter).

Both need `pip install pefile capstone`.

## License

GPL-3.0, see [LICENSE](LICENSE).
