#include "FileIndexCli.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <limits.h>

// Port of the prototype's indexer.py index_paths() traversal semantics:
//  - classification follows symlinks like os.walk (symlink-to-dir lands in the
//    dir list but is never descended into; other entries become file rows);
//  - per-file metadata comes from lstat (no symlink following);
//  - directories table stores paths as walked (base string as given), while
//    dir_state keys are normalized — exactly like the prototype;
//  - user excludes and system excludes prune subtrees; scanning "/" also
//    skips /mnt and /media unless requested explicitly.

static int64 NowUnix()
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64)ts.tv_sec;
}

// Lexical normalization matching os.path.normcase(os.path.normpath(os.path.abspath(p)))
// on POSIX: make absolute against cwd, collapse '//', drop '.' and resolve '..'
// lexically, strip trailing '/' (root stays '/'). Windows drive-letter quirks of
// the prototype are intentionally not ported yet.
static String NormalizePath(const String& p)
{
	String path = p;
	if(!path.IsEmpty() && path[0] != '/') {
		char cwd[PATH_MAX];
		if(getcwd(cwd, sizeof(cwd)))
			path = AppendFileName(String(cwd), path);
	}

	Vector<String> parts = Split(path, '/');
	Vector<String> out;
	for(int i = 0; i < parts.GetCount(); i++) {
		const String& s = parts[i];
		if(s.IsEmpty() || s == ".")
			continue;
		if(s == "..") {
			if(out.GetCount() > 0)
				out.Drop();
			continue;
		}
		out.Add(s);
	}
	String res = "/" + Join(out, "/");
	if(res == "//")
		res = "/";
	return res;
}

static bool IsExcluded(const String& raw_path, const Vector<String>& excludes_norm)
{
	String norm = NormalizePath(raw_path);
	for(int i = 0; i < excludes_norm.GetCount(); i++) {
		const String& exc = excludes_norm[i]; // already trailing-slash-free
		if(norm == exc)
			return true;
		if(norm.GetLength() > exc.GetLength() &&
		   norm.Mid(0, exc.GetLength() + 1) == exc + "/")
			return true;
	}
	return false;
}

struct DirListing {
	Vector<String>        files;   // everything non-dir after follow-classification
	Vector<String>        subdirs; // real subdirectories only (recursable)
};

static bool ListDir(const String& path, DirListing& out)
{
	DIR *d = opendir(path);
	if(!d)
		return false;
	struct dirent *ent;
	while((ent = readdir(d)) != NULL) {
		String name(ent->d_name);
		if(name == "." || name == "..")
			continue;
		String full = path[path.GetLength() - 1] == '/' ? path + name : path + "/" + name;

		struct stat st_l, st_f;
		if(lstat(full, &st_l) != 0)
			continue;
		bool is_dir_raw = S_ISDIR(st_l.st_mode);
		bool follows_to_dir = is_dir_raw;
		if(S_ISLNK(st_l.st_mode))
			follows_to_dir = (stat(full, &st_f) == 0) && S_ISDIR(st_f.st_mode);

		if(is_dir_raw)
			out.subdirs.Add(full);
		else if(!follows_to_dir)
			out.files.Add(full);
		// symlink-to-dir: counted like os.walk's dirnames but never indexed/recurse
	}
	closedir(d);
	return true;
}

void RunFullScan(Database& db, const Vector<String>& paths, const Vector<String>& excludes)
{
	Vector<String> exclude_norm;
	for(int i = 0; i < excludes.GetCount(); i++)
		exclude_norm.Add(NormalizePath(excludes[i]));
	if(exclude_norm.GetCount() > 0)
		Cout() << "Skipping directories: " << Join(exclude_norm, ", ") << "\n";

	static const char *SYSTEM_EXCLUDES[] = { "/proc", "/sys", "/dev", "/run", "/tmp", "/lost+found" };
	Vector<String> system_excludes;
	for(int i = 0; i < (int)(sizeof(SYSTEM_EXCLUDES) / sizeof(SYSTEM_EXCLUDES[0])); i++)
		system_excludes.Add(SYSTEM_EXCLUDES[i]);

	int64 start = NowUnix();
	int total_files = 0;
	int errors = 0;

	Vector<FileRow> batch;
	Vector<DirStateRow> state_rows;

	for(int pi = 0; pi < paths.GetCount(); pi++) {
		String base_path = paths[pi];

		struct stat st;
		if(stat(base_path, &st) != 0) {
			Cerr() << "Warning: path not found, skipping: " << base_path << "\n";
			continue;
		}
		String abs_base = NormalizePath(base_path);
		if(IsExcluded(base_path, exclude_norm)) {
			Cout() << "Skipping path (excluded): " << base_path << "\n";
			continue;
		}
		bool scanning_root = abs_base == "/";

		Cout() << "Starting index of: " << base_path << "\n";

		// Iterative DFS mirroring os.walk order closely enough for DB contents.
		Vector<String> stack;
		stack.Add(base_path);
		while(!stack.IsEmpty()) {
			String root = stack.Top();
			stack.Drop();

			if(IsExcluded(root, exclude_norm))
				continue;

			DirListing listing;
			if(!ListDir(root, listing)) {
				errors++;
				continue;
			}

			// Prune subdir list (excludes + system excludes + root-scan /mnt,/media rule)
			Vector<String> pruned;
			for(int i = 0; i < listing.subdirs.GetCount(); i++) {
				const String& sub = listing.subdirs[i];
				if(IsExcluded(sub, exclude_norm))
					continue;
				bool sys_exc = false;
				for(int j = 0; j < system_excludes.GetCount(); j++)
					sys_exc = sys_exc || NormalizePath(sub) == system_excludes[j];
				if(sys_exc)
					continue;
				if(scanning_root) {
					String n = NormalizePath(sub);
					if(n == "/mnt" || n == "/media")
						continue;
				}
				pruned.Add(sub);
			}

			int dir_id = db.GetOrCreateDirId(root);
			if(dir_id == 0) {
				errors++;
				continue;
			}

			struct stat dst;
			if(lstat(root, &dst) == 0) {
				DirStateRow row;
				row.path = NormalizePath(root);
				row.mtime = (int64)dst.st_mtime;
				row.nfiles = listing.files.GetCount();
				row.subdirs = pruned.GetCount();
				row.indexed_at = NowUnix();
				state_rows.Add(row);
				if(state_rows.GetCount() >= 5000) {
					db.SetDirStateMany(state_rows);
					state_rows.Clear();
				}
			}

			for(int i = 0; i < listing.files.GetCount(); i++) {
				const String& full = listing.files[i];
				struct stat fst;
				if(lstat(full, &fst) != 0) {
					errors++;
					continue;
				}
				FileRow r;
				r.dir_id = dir_id;
				r.filename = full.Mid(full.ReverseFind('/') + 1); // basename after last slash
				r.size = (int64)fst.st_size;
				r.mtime = (int64)fst.st_mtime;
				r.name_size_hash = HashNameSize(r.filename, r.size);
				// git_* columns stay NULL until git metadata support is ported
				r.git_tracked = -1;
				batch.Add(r);
				total_files++;
				if(batch.GetCount() >= 5000) {
					db.AddFilesBatch(batch);
					batch.Clear();
					Cerr() << "Indexed " << total_files << " files...\r";
				}
			}

			// Push reversed so LIFO pops siblings left-to-right, matching
			// os.walk's depth-first order (keeps directories.id allocation
			// identical to prototype-written databases).
			for(int i = pruned.GetCount() - 1; i >= 0; i--)
				stack.Add(pruned[i]);
		}
	}

	if(!batch.IsEmpty())
		db.AddFilesBatch(batch);
	if(!state_rows.IsEmpty())
		db.SetDirStateMany(state_rows);

	double elapsed = (double)(NowUnix() - start);
	Cout() << "\nDone! Indexed " << total_files << " files in " << elapsed << " s ("
	       << errors << " skipped/error entries).\n";
}