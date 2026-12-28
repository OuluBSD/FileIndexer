# AGENTS.md

## Project overview and rules

This project indexes the hard drives (and disk snapshots) of several machines into per-machine
SQLite3 databases, to find duplicates and map where files live. It is a C++/u++ port of an
earlier Python prototype (`pysrc/indexer.py`, `db.py`, `utils.py`); existing prototype
databases must stay readable and incrementally updatable.

### Key conventions

1. **Machine identity & database**: each machine indexes in its own environment; physical
   machines are identified by CPU model; DB file is named after the identifier
   (e.g. `index_AMD-FX6300.db`). Snapshot images (`.bin`) get their own DBs named after
   the image. **Placement**: the automatic home is `~/.filedb/index_<id>.db`
   (created on demand); override with `$FILEINDEX_DB` (exact path),
   `$FILEINDEX_DB_DIR` (directory) or `--db` (highest priority) — see README.
2. **Database size matters**: keep DBs small — directory paths live in a separate
   `directories` table instead of being repeated per file row.
3. **No content hashing**: duplicates are found via a 64-bit integer hash of
   `{filename}:{size}` (CRC32-based, see README), never by hashing file contents.
4. **Schema compatibility is sacred**: the SQLite schema (tables `directories`,
   `system_info`, `files`, `dir_state`; view `v_files`; all indices) must match the
   prototype exactly. Any change requires migrating old DBs explicitly.
5. **Incremental updates**: full scans write a `dir_state(path, mtime, nfiles, subdirs,
   indexed_at)` cache. `--update` walks the whole tree at scandir level (subdirectory
   mtimes do not propagate upward) and rewrites only changed directories (DELETE+INSERT),
   pruning vanished ones. A pure content change with same name+size is not detected —
   a full scan fixes that. Do not run `--update` on a corrupted DB with duplicate rows;
   rebuild it cleanly first.
6. **Classification fields**: `category` (`personal`, `personal_album`,
   `downloaded_media`, `external`, `archive_candidate`, `redundant_unpacked`) and
   `priority` (`keep`, `low_priority_preserve`, `trash_candidate`) support later
   automatic analysis. Agents may analyze DBs without touching the disks.
7. **Default excludes** when scanning root: `/proc`, `/sys`, `/dev`, `/run`, `/tmp`,
   `/lost+found`; `/mnt` and `/media` are not descended into unless requested. User
   exclusions come via `--exclude`.

### Code layout

- `uppsrc/FileIndex/` — headless core library: schema management (`Database`), the
  indexing engine (full scan + update), CRC hash. Uses `Core` and `plugin/sqlite3`.
- `uppsrc/FileIndexCli/` — console app for indexing runs (`--paths`, `--db`, `--exclude`,
  `--machine-name`, `--machine-alias`, `--update`).
- `uppsrc/FileIndexDup/` — duplicate analysis across multiple DB files.
- `tests/FileIndexCheck/` — check target: schema diff vs prototype-written DB, read-only
  access to existing large DBs, hash cross-checks, update round-trips.

### Build

Use uppbuilder with the BazaarCore assembly repo (options first, bare target last):

```sh
uppbuilder --bazaarcore <path-to-BazaarCore> -m CLANG <TargetName>
```

Binaries go to `bin/` in the repo dir; `.gitignore` excludes them and all `*.db*` data.
Never commit index databases.