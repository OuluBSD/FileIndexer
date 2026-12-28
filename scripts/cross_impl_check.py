#!/usr/bin/env python3
"""Cross-implementation equivalence harness for FileIndexer.

Runs the Python prototype indexer and the C++ FileIndexCli over identical
synthetic trees and verifies their SQLite databases are row-identical after:
  1. fresh full scans,
  2. mutate + incremental --update,
  3. dir_state wipe + --update (bootstrap path),
comparing each against a fresh full-scan ground truth.

Usage:
  cross_impl_check.py --pysrc <path-to-prototype-pysrc> --bindir <dir-with-FileIndexCli>

The prototype sources are needed only as an oracle; nothing private is stored
in this repository. Exits non-zero on any mismatch.
"""
import argparse
import os
import shutil
import sqlite3
import subprocess
import sys
import time


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode != 0:
        print("COMMAND FAILED:", " ".join(cmd))
        print(r.stdout[-2000:])
        print(r.stderr[-2000:])
        sys.exit(1)
    return r


def build_tree(root):
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root + "/T/sub1/deep")
    os.makedirs(root + "/T/sub2")
    os.makedirs(root + "/T/gone/keep")
    open(root + "/T/f1.txt", "w").write("a\n")
    open(root + "/T/sub1/x.bin", "w").write("bb\n")
    open(root + "/T/sub1/deep/y.md", "w").write("ccc\n")
    open(root + "/T/sub2/z.log", "w").write("dd\n")
    open(root + "/T/gone/old.txt", "w").write("ee\n")
    open(root + "/T/top.txt", "w").write("ff\n")
    os.symlink(root + "/T/f1.txt", root + "/T/sub2/link.txt")


def mutate(root):
    open(root + "/T/f1.txt", "w").write("aaa-new-content-longer\n")
    os.makedirs(root + "/T/newdir", exist_ok=True)
    open(root + "/T/newdir/n.txt", "w").write("n1\n")
    shutil.rmtree(root + "/T/gone")


def dump(path):
    c = sqlite3.connect(f"file:{path}?mode=ro", uri=True)
    dirs = sorted(c.execute("SELECT id, path FROM directories"))
    files = sorted(c.execute(
        "SELECT d.path, f.filename, f.size, f.mtime, f.name_size_hash,"
        " f.category, f.priority, f.git_repository, f.git_tracked, f.git_status"
        " FROM files f JOIN directories d ON f.dir_id = d.id"))
    state = sorted(c.execute("SELECT path, mtime, nfiles, subdirs FROM dir_state"))
    c.close()
    return dirs, files, state


LABELS = ("directories", "files", "dir_state")


def compare(label, a, b):
    da, db = dump(a), dump(b)
    ok = True
    for name, x, y in zip(LABELS, da, db):
        if x == y:
            print(f"  {label}: {name} MATCH ({len(x)} rows)")
        else:
            ok = False
            print(f"  {label}: {name} DIFF ({len(x)} vs {len(y)} rows)")
            sa, sb = set(x), set(y)
            for r in list(sa - sb)[:4]:
                print("    only-in-first:", r)
            for r in list(sb - sa)[:4]:
                print("    only-in-second:", r)
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pysrc", required=True, help="prototype pysrc directory")
    ap.add_argument("--bindir", required=True, help="directory containing FileIndexCli")
    args = ap.parse_args()

    cli = os.path.join(args.bindir, "FileIndexCli")
    if not os.access(cli, os.X_OK):
        sys.exit(f"FileIndexCli not executable at {cli}")

    work = "/tmp/fileindex-cross-impl"
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    tree = work + "/tree"
    build_tree(tree)

    py = sys.executable
    indexer = ["python3", "indexer.py"]
    all_ok = True

    # 1. fresh full scans
    run(indexer + ["--paths", tree, "--db", work + "/py_full.db"], cwd=args.pysrc)
    run([cli, "--paths", tree, "--db", work + "/cpp_full.db"])
    all_ok &= compare("fresh full scan", work + "/py_full.db", work + "/cpp_full.db")

    # 2. mutate + incremental update (both implementations from the same start)
    for suffix in ("py_upd", "cpp_upd"):
        shutil.copy(work + "/py_full.db" if suffix.startswith("py") else work + "/cpp_full.db",
                    work + f"/{suffix}.db")
    mutate(tree)
    time.sleep(1.1)
    run(indexer + ["--update", "--paths", tree, "--db", work + "/py_upd.db"], cwd=args.pysrc)
    run([cli, "--update", "--paths", tree, "--db", work + "/cpp_upd.db"])
    all_ok &= compare("updated py vs updated cpp", work + "/py_upd.db", work + "/cpp_upd.db")

    # 3. bootstrap: wipe dir_state, update again (no re-index expected)
    for src, dst in ((work + "/py_full.db", work + "/py_bs.db"),
                     (work + "/cpp_full.db", work + "/cpp_bs.db")):
        shutil.copy(src, dst)
    for f in (work + "/py_bs.db", work + "/cpp_bs.db"):
        c = sqlite3.connect(f)
        c.execute("DELETE FROM dir_state")
        c.commit()
        c.close()
    time.sleep(1.1)
    run(indexer + ["--update", "--paths", tree, "--db", work + "/py_bs.db"], cwd=args.pysrc)
    run([cli, "--update", "--paths", tree, "--db", work + "/cpp_bs.db"])
    all_ok &= compare("bootstrap py vs cpp", work + "/py_bs.db", work + "/cpp_bs.db")

    print("\nRESULT:", "ALL EQUIVALENT" if all_ok else "MISMATCHES FOUND")
    sys.exit(0 if all_ok else 1)


if __name__ == "__main__":
    main()