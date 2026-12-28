# FileIndexer

C++/u++ reimplementation of a Python file-indexing prototype: each machine indexes its hard
drives and disk snapshots into a per-machine **SQLite3** database for duplicate finding and
file mapping.

## Concept

- **Per-machine database**: one `index_<machine>.db` per machine, named after a cleaned CPU
  identifier (e.g. `index_AMD-FX6300.db`). Snapshots (`.bin` images) get their own DBs named
  after the image.
- **Compact schema**: directory paths are stored once in a `directories` table; the `files`
  table references them by id. See [schema details](#database-schema).
- **Duplicate detection without content hashing**: file contents are *not* hashed (I/O and
  time savings). Instead every row carries a 64-bit integer `name_size_hash` computed from
  `CRC32("{filename}:{size}")`, giving fast B-tree comparison across machines.
- **Incremental updates**: a `dir_state` cache (directory mtime, file count, subdir count)
  lets `--update` rescan only changed directories.
- **Classification fields**: `category` / `priority` columns on `files` support later
  automatic classification and migration planning.

## Database schema

SQLite3 with `PRAGMA journal_mode=WAL`, `synchronous=NORMAL`, `foreign_keys=ON`.

| Table | Columns |
|---|---|
| `directories` | `id INTEGER PK AUTOINCREMENT`, `path TEXT UNIQUE NOT NULL` |
| `system_info` | `key TEXT PK`, `value TEXT NOT NULL` |
| `files` | `id INTEGER PK AUTOINCREMENT`, `dir_id FK`, `filename TEXT`, `size INTEGER`, `mtime INTEGER`, `name_size_hash INTEGER`, `category TEXT NULL`, `priority TEXT NULL`, `git_repository TEXT NULL`, `git_tracked INTEGER NULL`, `git_status TEXT NULL` |
| `dir_state` | `path TEXT PK`, `mtime INTEGER`, `nfiles INTEGER`, `subdirs INTEGER`, `indexed_at INTEGER` |

View `v_files` joins `directories.path || '/' || filename` with the file columns.

Hash algorithm (`name_size_hash`): CRC32 (zlib polynomial) over the UTF-8 string
`"{filename}:{size}"`, packed as `(crc << 32) | (size & 0xFFFFFFFF)` and interpreted as a
signed 64-bit integer. Existing Python-prototype databases remain readable and
incrementally updatable.

## Packages

- `uppsrc/FileIndex` — headless core library (schema, indexing engine) built on the
  `plugin/sqlite3` package.
- `uppsrc/FileIndexCli` — console application: full scans and `--update` runs.
- `tests/FileIndexCheck` — test/check target.

## Building

Built with [uppbuilder](https://github.com/OuluBSD/UppBuilder) against the BazaarCore
assembly repository (provides `Core` and `plugin/sqlite3`):

```sh
uppbuilder --bazaarcore <path-to-BazaarCore> -m CLANG FileIndexCli
```

Binaries are placed in `bin/` inside the repository directory (excluded from git via
`.gitignore`).

## Database location

Each machine keeps its own index in `~/.filedb/index_<cpu-model>.db`
(automatically created). Precedence for the database path:

1. `--db FILE` command-line argument
2. `$FILEINDEX_DB` — exact database file path
3. `$FILEINDEX_DB_DIR` — directory holding `index_<cpu-model>.db`
4. default: `$HOME/.filedb/index_<cpu-model>.db`

Missing directories along resolved paths are created automatically. The env
vars are meant to be exported from the shell rc (`~/.bashrc`) per operator
preference.

## Usage

```sh
# Full scan into ~/.filedb/index_<this-machine>.db
# (default paths: /mnt/hd0..9, fallback /mnt)
FileIndexCli --paths /mnt/hd1 /mnt/hd2 --exclude /mnt/hd1/_temp

# Incremental update of an existing database
FileIndexCli --update --paths /mnt/hd1

# Explicit database instead of the automatic placement
FileIndexCli --db /srv/index_offline.db --paths /mnt/archive

# Duplicate analysis across several machine DBs (read-only)
FileIndexDup --min-mb 10 --top 50 ~/.filedb/index_A.db ~/.filedb/index_B.db
```