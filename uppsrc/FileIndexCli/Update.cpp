#include "FileIndexCli.h"
#include "ScanUtil.h"

#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <unordered_map>
#include <unordered_set>
#include <string>

// Port of the prototype's indexer.py update_paths() family:
//  - UpdateWalk: scandir-level walk of the whole tree; unchanged directories
//    (dir_state mtime/nfiles/subdirs match) are skipped, changed/new ones are
//    replaced (DELETE+INSERT, never appended);
//  - PruneRemoved: rows under scanned bases that vanished from disk are removed,
//    except beneath skipped directories (their contents were not examined);
//  - bootstrap: when dir_state is empty and the DB has no duplicate directory
//    paths, (name,size) sets per directory are compared against the DB and
//    only differing directories get re-indexed.

int64 NowUnix(); // defined in Scanner.cpp

using StrSet = std::unordered_set<std::string>;

static std::string ToStd(const String& s)
{
	return std::string(s.Begin(), s.GetLength());
}

struct UpdateStats {
	int indexed = 0;
	int skipped = 0;
	int files = 0;
	int errors = 0;
	int pruned_dirs = 0;
};

// Mirrors os.path.dirname on POSIX.
static String DirNameOf(const String& p)
{
	int q = p.ReverseFind('/');
	if(q < 0)
		return "";
	if(q == 0)
		return "/";
	return p.Left(q);
}

static bool UnderBase(const String& path, const Vector<String>& bases)
{
	for(int i = 0; i < bases.GetCount(); i++) {
		const String& b = bases[i];
		if(b == "/") {
			if(path.GetLength() > 0 && path[0] == '/')
				return true;
		}
		else if(path == b || (path.GetLength() > b.GetLength() &&
		                      path.Mid(0, b.GetLength() + 1) == b + "/"))
			return true;
	}
	return false;
}

// Shared subtree filter for the update walks (excludes + system + root rule).
static Vector<String> FilterRecurse(const DirListing& listing, const String& abs_base,
                                    const Vector<String>& exclude_norm,
                                    const Vector<String>& system_excludes)
{
	Vector<String> recurse;
	for(int i = 0; i < listing.subdirs.GetCount(); i++) {
		const String& sub = listing.subdirs[i];
		if(IsExcluded(sub, exclude_norm))
			continue;
		String n = NormalizePath(sub);
		bool sys_exc = false;
		for(int j = 0; j < system_excludes.GetCount(); j++)
			sys_exc = sys_exc || n == system_excludes[j];
		if(sys_exc)
			continue;
		if(abs_base == "/" && (n == "/mnt" || n == "/media"))
			continue;
		recurse.Add(sub);
	}
	return recurse;
}

static void BuildFileRows(const DirListing& listing,
                          int dir_id, Vector<FileRow>& rows, UpdateStats& stats)
{
	for(int i = 0; i < listing.files.GetCount(); i++) {
		const String& full = listing.files[i];
		struct stat fst;
		if(lstat(full, &fst) != 0) {
			stats.errors++;
			continue;
		}
		FileRow r;
		r.dir_id = dir_id;
		r.filename = full.Mid(full.ReverseFind('/') + 1);
		r.size = (int64)fst.st_size;
		r.mtime = (int64)fst.st_mtime;
		r.name_size_hash = HashNameSize(r.filename, r.size);
		r.git_tracked = -1; // git metadata columns stay NULL until ported
		rows.Add(r);
	}
}

static void UpdateWalk(Database& db, const String& base_path, const String& abs_base,
                       const Vector<String>& exclude_norm, const Vector<String>& system_excludes,
                       StrSet& existing_dirs, StrSet& skipped_dirs, UpdateStats& stats)
{
	Vector<String> stack;
	stack.Add(base_path);
	while(!stack.IsEmpty()) {
		String dir_path = stack.Top();
		stack.Drop();

		struct stat dst;
		DirListing listing;
		if(lstat(dir_path, &dst) != 0 || !ListDir(dir_path, listing)) {
			stats.errors++;
			continue;
		}

		Vector<String> recurse = FilterRecurse(listing, abs_base, exclude_norm, system_excludes);

		int64 dir_mtime = (int64)dst.st_mtime;
		int nfiles = listing.files.GetCount();
		int subdirs = recurse.GetCount();

		int64 pmtime; int pnfiles; int psubdirs;
		if(db.GetDirState(dir_path, pmtime, pnfiles, psubdirs) &&
		   pmtime == dir_mtime && pnfiles == nfiles && psubdirs == subdirs) {
			// Unchanged: skip THIS directory's rewrite but always descend —
			// subdir mtimes do not propagate upward.
			stats.skipped++;
			existing_dirs.insert(ToStd(dir_path));
			for(int i = 0; i < recurse.GetCount(); i++)
				existing_dirs.insert(ToStd(recurse[i]));
			for(int i = 0; i < recurse.GetCount(); i++)
				stack.Add(recurse[i]);
			continue;
		}

		int dir_id = db.GetOrCreateDirId(dir_path);
		if(dir_id == 0) {
			stats.errors++;
			continue;
		}
		Vector<FileRow> rows;
		BuildFileRows(listing, dir_id, rows, stats);
		db.ReplaceFilesForDir(dir_id, rows);
		db.SetDirState(dir_path, dir_mtime, nfiles, subdirs, NowUnix());
		stats.indexed++;
		stats.files += rows.GetCount();
		existing_dirs.insert(ToStd(dir_path));
		for(int i = 0; i < recurse.GetCount(); i++) {
			existing_dirs.insert(ToStd(recurse[i]));
			stack.Add(recurse[i]);
		}
	}
}

static void PruneRemoved(Database& db, const Vector<String>& prune_bases,
                         const StrSet& existing_dirs, const StrSet& skipped_dirs,
                         UpdateStats& stats)
{
	auto kept = [&](const String& path) {
		if(existing_dirs.count(ToStd(path)))
			return true;
		// Rows under a skipped directory survive: its contents were not examined.
		String ancestor = path;
		for(;;) {
			String parent = DirNameOf(ancestor);
			if(parent.IsEmpty() || parent == ancestor)
				break;
			if(skipped_dirs.count(ToStd(parent)))
				return true;
			ancestor = parent;
		}
		return false;
	};

	Vector<int> prune_ids;
	Vector<String> prune_paths;
	Vector<DirPathRef> all = db.GetAllDirectoryPaths();
	for(int i = 0; i < all.GetCount(); i++) {
		const String& path = all[i].path;
		if(!UnderBase(path, prune_bases) || kept(path))
			continue;
		prune_ids.Add(all[i].id);
		prune_paths.Add(path);
	}
	db.PrunePaths(prune_ids, prune_paths);
	stats.pruned_dirs = prune_ids.GetCount();

	// Orphan dir_state rows (no matching directories row) under the bases.
	Vector<String> stale_state;
	Vector<String> state_paths = db.GetDirStatePaths();
	for(int i = 0; i < state_paths.GetCount(); i++) {
		const String& p = state_paths[i];
		if(UnderBase(p, prune_bases) && !kept(p))
			stale_state.Add(p);
	}
	db.DeleteDirStatePaths(stale_state);
	if(!prune_ids.IsEmpty() || !stale_state.IsEmpty()) {
		Cerr() << "Pruned " << prune_ids.GetCount() << " vanished directory row sets (+"
		       << stale_state.GetCount() << " orphan dir_state rows).\n";
	}
}

// Builds the dir_state cache over an existing clean DB without full re-indexing:
// per directory, compares (name,size) sets disk-vs-DB; matches are marked
// verified, differences are returned for targeted indexing.
static void BootstrapDirState(Database& db, const String& base_path, const String& abs_base,
                              const Vector<String>& exclude_norm, const Vector<String>& system_excludes,
                              UpdateStats& stats, StrSet& existing_dirs,
                              StrSet& verified, StrSet& needs)
{
	db.EnsureFilesDirIndex();

	std::unordered_map<long long, std::unordered_map<std::string, long long>> db_rows;
	db.Query("SELECT dir_id, filename, size FROM files", [&](SqlCursor& c) {
		String name = c.GetText(1);
		db_rows[c.GetInt64(0)][std::string(name.Begin(), name.GetLength())] = c.GetInt64(2);
	});
	VectorMap<String, int> path_to_id;
	{
		Vector<DirPathRef> dirs = db.GetAllDirectoryPaths();
		for(int i = 0; i < dirs.GetCount(); i++)
			path_to_id.Add(dirs[i].path, dirs[i].id);
	}

	Vector<DirStateRow> state_rows;
	Vector<String> stack;
	stack.Add(base_path);
	while(!stack.IsEmpty()) {
		String dir_path = stack.Top();
		stack.Drop();

		struct stat dst;
		DirListing listing;
		if(lstat(dir_path, &dst) != 0 || !ListDir(dir_path, listing)) {
			stats.errors++;
			continue;
		}

		// Disk (name -> lstat size) for non-directory entries.
		std::unordered_map<std::string, long long> disk_files;
		for(int i = 0; i < listing.files.GetCount(); i++) {
			struct stat fst;
			if(lstat(listing.files[i], &fst) == 0)
				disk_files[ToStd(listing.files[i].Mid(listing.files[i].ReverseFind('/') + 1))] = (long long)fst.st_size;
		}

		Vector<String> recurse = FilterRecurse(listing, abs_base, exclude_norm, system_excludes);

		int *pid = path_to_id.FindPtr(dir_path);
		int dir_id = pid ? *pid : 0;
		bool matches = dir_id != 0;
		if(matches) {
			auto it = db_rows.find(dir_id);
			matches = it != db_rows.end() && it->second == disk_files;
		}
		if(matches) {
			DirStateRow row;
			row.path = dir_path;
			row.mtime = (int64)dst.st_mtime;
			row.nfiles = (int)disk_files.size();
			row.subdirs = recurse.GetCount();
			row.indexed_at = NowUnix();
			state_rows.Add(row);
			verified.insert(ToStd(dir_path));
			existing_dirs.insert(ToStd(dir_path));
			if(state_rows.GetCount() >= 5000) {
				db.SetDirStateMany(state_rows);
				state_rows.Clear();
			}
		}
		else {
			needs.insert(ToStd(dir_path));
		}
		for(int i = 0; i < recurse.GetCount(); i++)
			stack.Add(recurse[i]);
	}
	if(!state_rows.IsEmpty()) {
		db.SetDirStateMany(state_rows);
		state_rows.Clear();
	}
}

// Indexes only the bootstrap-flagged directories and descends into new/changed
// children; verified subtrees are recorded as existing (kept from pruning) but
// not re-indexed.
void IndexSelectedDirs(Database& db, const StrSet& needs, const String& base_path,
                       const String& abs_base, const Vector<String>& exclude_norm,
                       const Vector<String>& system_excludes, const StrSet& verified,
                       StrSet& existing_dirs, UpdateStats& stats)
{
	StrSet seen;
	Vector<String> stack;
	// NormalizePath("/") keeps its slash, so the generic prefix test below would
	// require "//" and silently drop every candidate when the base is the root.
	bool root_base = (abs_base == "/");
	for(auto it = needs.begin(); it != needs.end(); ++it) {
		String p = it->c_str();
		if(root_base) {
			if(p.GetLength() > 1 && p[0] == '/')
				stack.Add(p);
		}
		else if(p == abs_base || (p.GetLength() > abs_base.GetLength() &&
		                          p.Mid(0, abs_base.GetLength() + 1) == abs_base + "/"))
			stack.Add(p);
	}
	while(!stack.IsEmpty()) {
		String dir_path = stack.Top();
		stack.Drop();
		if(seen.count(ToStd(dir_path)))
			continue;
		seen.insert(ToStd(dir_path));

		struct stat dst;
		DirListing listing;
		if(lstat(dir_path, &dst) != 0 || !ListDir(dir_path, listing)) {
			stats.errors++;
			continue;
		}

		Vector<String> recurse = FilterRecurse(listing, abs_base, exclude_norm, system_excludes);

		int dir_id = db.GetOrCreateDirId(dir_path);
		if(dir_id == 0) {
			stats.errors++;
			continue;
		}
		Vector<FileRow> rows;
		BuildFileRows(listing, dir_id, rows, stats);
		db.ReplaceFilesForDir(dir_id, rows);
		db.SetDirState(dir_path, (int64)dst.st_mtime, listing.files.GetCount(),
		               recurse.GetCount(), NowUnix());
		stats.indexed++;
		stats.files += rows.GetCount();
		existing_dirs.insert(ToStd(dir_path));
		for(int i = 0; i < recurse.GetCount(); i++) {
			if(verified.count(ToStd(recurse[i])))
				existing_dirs.insert(ToStd(recurse[i]));
			else
				stack.Add(recurse[i]);
		}
	}
}

void RunIncrementalUpdate(Database& db, const Vector<String>& paths, const Vector<String>& excludes)
{
	Cout() << "Updating database (--update)\n";

	Vector<String> exclude_norm;
	for(int i = 0; i < excludes.GetCount(); i++)
		exclude_norm.Add(NormalizePath(excludes[i]));
	if(!exclude_norm.IsEmpty())
		Cout() << "Skipping directories: " << Join(exclude_norm, ", ") << "\n";

	Vector<String> system_excludes = SystemExcludes();

	StrSet existing_dirs, skipped_dirs;
	UpdateStats stats;
	int64 start = NowUnix();

	Vector<String> prune_bases;
	int bootstrap_pending = -1; // -1 undecided, 0 no, 1 yes

	for(int pi = 0; pi < paths.GetCount(); pi++) {
		String base_path = paths[pi];
		String abs_base = NormalizePath(base_path);
		if(IsExcluded(base_path, exclude_norm)) {
			Cout() << "Skipping path (excluded): " << base_path << "\n";
			continue;
		}
		prune_bases.Add(base_path);

		if(access(base_path, F_OK) != 0) {
			Cerr() << "Warning: path not found on disk, its rows will be pruned.\n";
			continue;
		}

		if(bootstrap_pending < 0) {
			if(db.DirStateEmpty() && db.HasDirectories()) {
				bool unique = true;
				db.Query("SELECT COUNT(*), COUNT(DISTINCT path) FROM directories", [&](SqlCursor& c) {
					unique = c.GetInt64(0) == c.GetInt64(1);
				});
				if(unique) {
					bootstrap_pending = 1;
					Cout() << "dir_state empty and DB intact: bootstrapping cache "
					       "(name+size comparison, no full re-index)...\n";
				}
				else {
					bootstrap_pending = 0;
					Cerr() << "DB has duplicate directories rows — no bootstrap "
					       "(rebuild the DB cleanly first).\n";
				}
			}
			else {
				bootstrap_pending = 0;
			}
		}

		if(bootstrap_pending) {
			StrSet verified, needs;
			BootstrapDirState(db, base_path, abs_base, exclude_norm, system_excludes,
			                  stats, existing_dirs, verified, needs);
			Cout() << "Bootstrapped " << verified.size() << " directories into dir_state; "
			       << needs.size() << " need indexing.\n";
			IndexSelectedDirs(db, needs, base_path, abs_base, exclude_norm, system_excludes,
			                  verified, existing_dirs, stats);
			continue;
		}

		Cout() << "Updating index at: " << base_path << "\n";
		UpdateWalk(db, base_path, abs_base, exclude_norm, system_excludes,
		           existing_dirs, skipped_dirs, stats);
	}

	PruneRemoved(db, prune_bases, existing_dirs, skipped_dirs, stats);
	db.Close();

	double elapsed = (double)(NowUnix() - start);
	Cout() << "\nUpdate done: " << stats.indexed << " directories re-indexed, "
	       << stats.skipped << " skipped unchanged, " << stats.files << " files, "
	       << stats.pruned_dirs << " directories pruned, " << stats.errors
	       << " errors, in " << elapsed << " s.\n";
}