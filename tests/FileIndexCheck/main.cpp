// FileIndexer console check:
//  - name_size_hash cross-check vectors generated from the Python prototype,
//  - schema equality vs the canonical sqlite_master of a prototype-written DB,
//  - Database unit semantics (dir-id dedup + param-binding regression, replace,
//    prune, dir_state, system_info, v_files join),
//  - optional read-only inspection of an existing index DB (pass its path as
//    the first argument): hash spot-checks over sampled rows.
#include <Core/Core.h>
#include <FileIndex/FileIndex.h>

#include <stdio.h>
#include <stdlib.h>
#include <string>

using namespace Upp;
using namespace Upp::FileIndex;

static int failures = 0, passes = 0;
#define CHECK(cond, msg) do { if(!(cond)) { failures++; Cout() << "FAIL: " << msg << "\n"; } \
        else { passes++; Cout() << "ok:   " << msg << "\n"; } } while(0)

// ---------------------------------------------------------------------------
// Hash vectors (expected values computed with the prototype's utils).
// ---------------------------------------------------------------------------

struct HashVector {
	const char *name;
	int64       size;
	int64       expected;
};

static const HashVector HASH_VECTORS[] = {
	{ "README.md",                                     0,              -2980681147073167360LL },
	{ "archive.tar.gz",                             1024,              -1604396213220670464LL },
	{ "photo IMG_0001.JPEG",                  12345678,               6218521468141855054LL },
	{ "Suomi_\xc3\xa4\xc3\xb6.mp3",                     42,               -230950239865929686LL },
	{ "a",                                            1,              -4457536386588737535LL },
	{ "",                                             0,               4803647734886170624LL },
	{ "long-filename-with-dashes-and_numbers-9.txt", 1099511627776LL,  -677499484279668736LL },
};

static void TestHashVectors()
{
	for(int i = 0; i < (int)(sizeof(HASH_VECTORS) / sizeof(HASH_VECTORS[0])); i++) {
		int64 got = HashNameSize(HASH_VECTORS[i].name, HASH_VECTORS[i].size);
		CHECK(got == HASH_VECTORS[i].expected,
		      String("hash vector ") + (i + 1) + " matches prototype");
	}
}

// ---------------------------------------------------------------------------
// Schema equality vs the canonical normalized sqlite_master dump of a
// database written by the Python prototype (db.py). Normalization: strip
// '--' comments, collapse whitespace, lowercase — mirroring the reference
// generator. Auto-indexes (empty sql) are structural and excluded.
// ---------------------------------------------------------------------------

struct SchemaRef {
	const char *name;
	const char *sql; // already normalized
};

static const SchemaRef SCHEMA_REF[] = {
	{ "idx_category",   "create index idx_category on files(category)" },
	{ "idx_dir_id",     "create index idx_dir_id on files(dir_id)" },
	{ "idx_filename",   "create index idx_filename on files(filename)" },
	{ "idx_git_tracked","create index idx_git_tracked on files(git_tracked)" },
	{ "idx_hash",       "create index idx_hash on files(name_size_hash)" },
	{ "idx_priority",   "create index idx_priority on files(priority)" },
	{ "dir_state",      "create table dir_state ( path text primary key, mtime integer not null, nfiles integer not null, subdirs integer not null, indexed_at integer not null )" },
	{ "directories",    "create table directories ( id integer primary key autoincrement, path text unique not null )" },
	{ "files",          "create table files ( id integer primary key autoincrement, dir_id integer not null, filename text not null, size integer not null, mtime integer not null, name_size_hash integer not null, category text default null, priority text default null, git_repository text default null, git_tracked integer default null, git_status text default null, foreign key (dir_id) references directories(id) )" },
	{ "system_info",    "create table system_info ( key text primary key, value text not null )" },
	{ "sqlite_sequence","create table sqlite_sequence(name,seq)" },
	{ "v_files",        "create view v_files as select d.path || '/' || f.filename as full_path, f.filename, f.size, f.mtime, f.name_size_hash, f.category, f.priority, f.git_repository, f.git_tracked, f.git_status from files f join directories d on f.dir_id = d.id" },
};

static String NormalizeSql(const String& sql)
{
	String res;
	bool in_comment = false;
	for(int i = 0; i < sql.GetLength(); i++) {
		char c = sql[i];
		if(in_comment) {
			if(c == '\n')
				in_comment = false;
			continue;
		}
		if(c == '-' && i + 1 < sql.GetLength() && sql[i + 1] == '-') {
			in_comment = true;
			i++;
			continue;
		}
		res += c;
	}
	// collapse whitespace, trim
	String collapsed;
	bool sp = false;
	for(int i = 0; i < res.GetLength(); i++) {
		char c = res[i];
		if(c == ' ' || c == '\n' || c == '\t' || c == '\r') {
			if(!sp && !collapsed.IsEmpty()) {
				collapsed += ' ';
				sp = true;
			}
			continue;
		}
		sp = false;
		if(c >= 'A' && c <= 'Z')
			c += 32;
		collapsed += c;
	}
	return collapsed;
}

static void TestSchemaEquality(const String& db_path)
{
	Database db;
	CHECK(db.Open(db_path), "C++ Database opens fresh DB at " + db_path);

	VectorMap<String, String> actual;
	db.Query("SELECT name, sql FROM sqlite_master", [&](SqlCursor& c) {
		String sql = c.GetText(1);
		if(sql.IsEmpty()) // sqlite_autoindex_* entries carry no sql text
			return;
		actual.Add(c.GetText(0), NormalizeSql(sql));
	});

	for(int i = 0; i < (int)(sizeof(SCHEMA_REF) / sizeof(SCHEMA_REF[0])); i++) {
		String *got = actual.FindPtr(String(SCHEMA_REF[i].name));
		CHECK(got != NULL && *got == String(SCHEMA_REF[i].sql),
		      String("schema object '") + SCHEMA_REF[i].name + "' identical to prototype DB");
	}
	CHECK(actual.GetCount() == (int)(sizeof(SCHEMA_REF) / sizeof(SCHEMA_REF[0])),
	      String("no extra schema objects (got ") + AsString(actual.GetCount()) + ")");
	db.Close();
}

// ---------------------------------------------------------------------------
// Database unit semantics, including the param-binding regression:
// GetOrCreateDirId must FIND existing rows (its SELECT once shipped without
// binding the path parameter, which broke --update on existing databases).
// ---------------------------------------------------------------------------

static void TestUnitSemantics(const String& db_path)
{
	Database db;
	CHECK(db.Open(db_path), "unit-semantics DB opens");

	int id1 = db.GetOrCreateDirId("/t/x");
	int id1b = db.GetOrCreateDirId("/t/x");
	int id2 = db.GetOrCreateDirId("/t/y");
	CHECK(id1 > 0 && id1 == id1b && id1 != id2, "GetOrCreateDirId dedups by path");

	// Regression: a FRESH handle must still find the previously inserted row.
	Database reopen;
	CHECK(reopen.Open(db_path), "reopen for binding regression");
	int id1_reopen = reopen.GetOrCreateDirId("/t/x");
	CHECK(id1 > 0 && id1_reopen == id1, "GetOrCreateDirId SELECT binds path (regression)");
	reopen.Close();

	FileRow r1, r2;
	r1.dir_id = id1; r1.filename = "one.txt"; r1.size = 11; r1.mtime = 1000;
	r1.name_size_hash = HashNameSize("one.txt", 11); r1.git_tracked = -1;
	r2.dir_id = id1; r2.filename = "two.txt"; r2.size = 22; r2.mtime = 2000;
	r2.name_size_hash = HashNameSize("two.txt", 22); r2.git_tracked = -1;
	Vector<FileRow> rows;
	rows.Add(r1);
	rows.Add(r2);
	db.AddFilesBatch(rows);

	int count = 0;
	db.Query("SELECT COUNT(*) FROM files WHERE dir_id = " + AsString(id1), [&](SqlCursor& c) {
		count = (int)c.GetInt64(0);
	});
	CHECK(count == 2, "AddFilesBatch inserts both rows");

	String full_path;
	db.Query("SELECT full_path FROM v_files WHERE filename = 'two.txt'", [&](SqlCursor& c) {
		full_path = c.GetText(0);
	});
	CHECK(full_path == "/t/x/two.txt", "v_files joins directory path and filename");

	// ReplaceFilesForDir replaces instead of appending.
	Vector<FileRow> single;
	single.Add(r2);
	db.ReplaceFilesForDir(id1, single);
	count = 0;
	db.Query("SELECT COUNT(*) FROM files WHERE dir_id = " + AsString(id1), [&](SqlCursor& c) {
		count = (int)c.GetInt64(0);
	});
	CHECK(count == 1, "ReplaceFilesForDir replaces rows");

	// system_info round trip
	db.SaveSystemInfo("cpu_model", "TEST-CPU");
	CHECK(db.GetSystemInfo("cpu_model") == "TEST-CPU", "system_info round trip");
	db.SaveSystemInfo("machine_aliases", "[\"a\", \"b\"]");
	CHECK(db.GetSystemInfo("machine_aliases") == "[\"a\", \"b\"]", "system_info JSON value round trip");

	// dir_state lifecycle
	CHECK(db.DirStateEmpty(), "dir_state starts empty");
	db.SetDirState("/t/x", 555, 1, 0, 999);
	int64 m; int nf, sd;
	CHECK(db.GetDirState("/t/x", m, nf, sd) && m == 555 && nf == 1 && sd == 0,
	      "dir_state set/get");
	DirStateRow dr;
	dr.path = "/t/y"; dr.mtime = 777; dr.nfiles = 3; dr.subdirs = 1; dr.indexed_at = 888;
	Vector<DirStateRow> many;
	many.Add(dr);
	db.SetDirStateMany(many);
	CHECK(!db.DirStateEmpty() && db.HasDirectories(), "bulk dir_state + HasDirectories");

	// prune cascades files + dir_state + directories
	Vector<int> prune_ids;
	prune_ids.Add(id1);
	Vector<String> prune_paths;
	prune_paths.Add("/t/x");
	db.PrunePaths(prune_ids, prune_paths);
	count = 0;
	db.Query("SELECT COUNT(*) FROM files WHERE dir_id = " + AsString(id1), [&](SqlCursor& c) {
		count = (int)c.GetInt64(0);
	});
	int dirs_left = 0;
	db.Query("SELECT COUNT(*) FROM directories", [&](SqlCursor& c) {
		dirs_left = (int)c.GetInt64(0);
	});
	bool state_gone = !db.GetDirState("/t/x", m, nf, sd);
	CHECK(count == 0 && dirs_left == 1 && state_gone, "PrunePaths cascades files/dir_state/directories");
	db.Close();
}

// ---------------------------------------------------------------------------
// Optional read-only inspection of a real index database (argument 1).
// Verifies the view answers and that stored name_size_hash values agree with
// recomputation on sampled rows.
// ---------------------------------------------------------------------------

static void TestReadOnlyInspect(const String& db_path)
{
	Database db;
	if(!db.OpenReadOnly(db_path)) {
		failures++;
		Cout() << "FAIL: cannot open read-only " << db_path << ": " << db.GetError() << "\n";
		return;
	}
	int64 total = 0, bytes = 0;
	db.Query("SELECT COUNT(*), SUM(size) FROM files", [&](SqlCursor& c) {
		total = c.GetInt64(0);
		bytes = c.GetInt64(1);
	});
	Cout() << "inspect: " << total << " files, " << bytes << " bytes\n";
	CHECK(total > 0, "read-only DB has file rows");

	String view_probe;
	db.Query("SELECT full_path FROM v_files LIMIT 1", [&](SqlCursor& c) {
		view_probe = c.GetText(0);
	});
	CHECK(!view_probe.IsEmpty() && view_probe.Find('/') >= 0, "v_files queryable read-only");

	// Sample up to 5000 rows spread across the table; recompute hashes.
	int sampled = 0, mismatches = 0;
	db.Query("SELECT filename, size, name_size_hash FROM files LIMIT 5000 OFFSET (SELECT COUNT(*)/2 FROM files)",
	         [&](SqlCursor& c) {
		sampled++;
		String fname = c.GetText(0);
		int64 size = c.GetInt64(1), stored = c.GetInt64(2);
		if(HashNameSize(fname, size) != stored)
			mismatches++;
	});
	Cout() << "inspect: hash-checked " << sampled << " sampled rows\n";
	CHECK(sampled > 0 && mismatches == 0, "stored hashes match recomputation on sample");
	db.Close();
}

CONSOLE_APP_MAIN
{
	const Vector<String>& args = CommandLine();
	String work = "/tmp/fileindex-check";
	String rm_cmd = "rm -rf '" + work + "'";
	system(~rm_cmd);
	String mk_cmd = "mkdir -p '" + work + "'";
	system(~mk_cmd);

	TestHashVectors();
	TestSchemaEquality(work + "/schema.db");
	TestUnitSemantics(work + "/unit.db");
	if(args.GetCount() > 0)
		TestReadOnlyInspect(args[0]);

	Cout() << "\n" << passes << " passed, " << failures << " failed\n";
	if(failures)
		Exit(1);
}