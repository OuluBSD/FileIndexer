#include <Core/Core.h>
#include <FileIndex/FileIndex.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <algorithm>

using namespace Upp;
using namespace Upp::FileIndex;

// Port of the prototype's find_top_duplicates.py: group rows by name_size_hash
// across all given DBs, keep groups with more than one copy, sort by file size
// descending and print the largest ones with wasted-space totals. Databases are
// opened strictly read-only.

struct DupEntry {
	std::string comp;      // machine/component name derived from the DB filename
	std::string full_path;
	long long        size;
};

struct DupGroup {
	long long           size;
	long long           wasted;
	std::vector<DupEntry> entries;
};

static std::string FormatSize(double bytes)
{
	static const char *UNITS[] = { "B", "KB", "MB", "GB", "TB" };
	char buf[64];
	for(int i = 0; i < 5; i++) {
		if(bytes < 1024.0) {
			snprintf(buf, sizeof(buf), "%.2f %s", bytes, UNITS[i]);
			return buf;
		}
		bytes /= 1024.0;
	}
	snprintf(buf, sizeof(buf), "%.2f PB", bytes);
	return buf;
}

static std::string WithCommas(long long v)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "%lld", v);
	std::string s(buf);
	std::string res;
	int n = (int)s.size();
	for(int i = 0; i < n; i++) {
		if(i > 0 && (n - i) % 3 == 0)
			res += ',';
		res += s[i];
	}
	return res;
}

static std::string CompNameFromFile(const String& db_path)
{
	String base = db_path;
	int q = base.ReverseFind('/');
	if(q >= 0)
		base = base.Mid(q + 1);
	if(base.Left(6) == "index_")
		base = base.Mid(6);
	if(base.Right(3) == ".db")
		base = base.Mid(0, base.GetLength() - 3);
	return std::string(base.Begin(), base.GetLength());
}

static bool HasPrefixSuffix(const String& name, const String& prefix, const String& suffix)
{
	return name.Left(prefix.GetLength()) == prefix &&
	       name.GetLength() >= (int)(prefix.GetLength() + suffix.GetLength()) &&
	       name.Right(suffix.GetLength()) == suffix;
}

static void Usage()
{
	Cerr() << "Usage: FileIndexDup [--min-mb N] [--top N] [db1.db db2.db ...]\n"
	          "Without DB arguments, index_*.db files in the working directory are used.\n";
}

CONSOLE_APP_MAIN
{
	const Vector<String>& args = CommandLine();

	int min_mb = 10;
	int limit = 100;
	Vector<String> db_files;

	for(int i = 0; i < args.GetCount(); i++) {
		String a = args[i];
		if(a == "--min-mb" || a == "--top") {
			if(i + 1 >= args.GetCount()) { Cerr() << a << " needs a value\n"; Usage(); Exit(2); }
			long v = strtol(args[i + 1], NULL, 10);
			if(a == "--min-mb") min_mb = (int)v; else limit = (int)v;
			i++;
		}
		else if(a.Left(2) == "--") {
			Cerr() << "Unknown option: " << a << "\n";
			Usage();
			Exit(2);
		}
		else {
			db_files.Add(a);
		}
	}

	if(db_files.IsEmpty()) {
		DIR *d = opendir(".");
		if(d) {
			struct dirent *ent;
			while((ent = readdir(d)) != NULL) {
				String name(ent->d_name);
				if(HasPrefixSuffix(name, "index_", ".db"))
					db_files.Add(name);
			}
			closedir(d);
		}
		Sort(db_files); // lexicographic, like Python's sorted(glob(...))
	}

	Cout() << "Examining " << db_files.GetCount() << " databases...\n";

	long long min_size_bytes = (long long)min_mb * 1024 * 1024;
	std::unordered_map<long long, std::vector<DupEntry>> hash_map;
	long long total_files = 0, total_bytes = 0;

	for(int i = 0; i < db_files.GetCount(); i++) {
		Database db;
		if(!db.OpenReadOnly(db_files[i])) {
			Cerr() << "Cannot open " << db_files[i] << ": " << db.GetError() << "\n";
			continue;
		}
		std::string comp = CompNameFromFile(db_files[i]);

		db.Query("SELECT COUNT(*), SUM(size) FROM files", [&](SqlCursor& c) {
			total_files += c.GetInt64(0);
			total_bytes += c.GetInt64(1);
		});

		String sql = String("SELECT d.path, f.filename, f.size, f.name_size_hash FROM files f ") +
		             "JOIN directories d ON f.dir_id = d.id WHERE f.size >= " + AsString(min_size_bytes);
		db.Query(sql, [&](SqlCursor& c) {
			DupEntry e;
			e.comp = comp;
			String fname = c.GetText(1);
			e.full_path = std::string(c.GetText(0).Begin(), c.GetText(0).GetLength()) + "/" +
			              std::string(fname.Begin(), fname.GetLength());
			e.size = c.GetInt64(2);
			hash_map[c.GetInt64(3)].push_back(e);
		});
		db.Close();
	}

	Cout() << "\nAll databases together: " << WithCommas(total_files) << " files, "
	       << FormatSize((double)total_bytes).c_str() << "\n";

	std::vector<DupGroup> groups;
	groups.reserve(hash_map.size() / 4 + 1);
	for(auto it = hash_map.begin(); it != hash_map.end(); ++it) {
		if(it->second.size() <= 1)
			continue;
		DupGroup g;
		g.size = it->second[0].size;
		g.wasted = ((long long)it->second.size() - 1) * g.size;
		g.entries = it->second;
		groups.push_back(g);
	}

	std::sort(groups.begin(), groups.end(), [](const DupGroup& a, const DupGroup& b) {
		return a.size > b.size;
	});

	Cout() << "\nFound " << WithCommas((long long)groups.size()) << " duplicate groups (over "
	       << min_mb << " MB).\n";
	int shown = std::min((int)groups.size(), limit);
	Cout() << "Top " << shown << " largest duplicates:\n\n";

	for(int rank = 0; rank < shown; rank++) {
		const DupGroup& g = groups[rank];
		size_t slash = g.entries[0].full_path.rfind('/');
		std::string fname = slash == std::string::npos ? g.entries[0].full_path
		                   : g.entries[0].full_path.substr(slash + 1);
		Cout() << "#" << (rank + 1)
		       << " | " << FormatSize((double)g.size).c_str()
		       << " (" << WithCommas(g.size).c_str() << " B)"
		       << " | Copies: " << g.entries.size()
		       << " | Wasted: " << FormatSize((double)g.wasted).c_str()
		       << " | File: " << fname.c_str() << "\n";
		for(size_t j = 0; j < g.entries.size(); j++)
			Cout() << "      - [" << g.entries[j].comp.c_str() << "] "
			       << g.entries[j].full_path.c_str() << "\n";
		Cout() << "\n";
	}
}