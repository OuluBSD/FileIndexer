#include "FileIndex.h"

#include <sqlite3.h>

namespace Upp {

namespace FileIndex {

// ---------------------------------------------------------------------------
// Schema, kept semantically identical to the Python prototype's db.py so that
// databases written by either implementation are interchangeable. (The
// compatibility check normalizes whitespace/comments when diffing schema SQL.)
// ---------------------------------------------------------------------------

static const char *SQL_DIRECTORIES =
	"CREATE TABLE IF NOT EXISTS directories ("
	"    id INTEGER PRIMARY KEY AUTOINCREMENT,"
	"    path TEXT UNIQUE NOT NULL"
	" );";

static const char *SQL_SYSTEM_INFO =
	"CREATE TABLE IF NOT EXISTS system_info ("
	"    key TEXT PRIMARY KEY,"
	"    value TEXT NOT NULL"
	" );";

static const char *SQL_FILES =
	"CREATE TABLE IF NOT EXISTS files ("
	"    id INTEGER PRIMARY KEY AUTOINCREMENT,"
	"    dir_id INTEGER NOT NULL,"
	"    filename TEXT NOT NULL,"
	"    size INTEGER NOT NULL,"
	"    mtime INTEGER NOT NULL,"
	"    name_size_hash INTEGER NOT NULL,"
	"    category TEXT DEFAULT NULL,"
	"    priority TEXT DEFAULT NULL,"
	"    git_repository TEXT DEFAULT NULL,"
	"    git_tracked INTEGER DEFAULT NULL,"
	"    git_status TEXT DEFAULT NULL,"
	"    FOREIGN KEY (dir_id) REFERENCES directories(id)"
	" );";

static const char *SQL_DIR_STATE =
	"CREATE TABLE IF NOT EXISTS dir_state ("
	"    path TEXT PRIMARY KEY,"
	"    mtime INTEGER NOT NULL,"
	"    nfiles INTEGER NOT NULL,"
	"    subdirs INTEGER NOT NULL,"
	"    indexed_at INTEGER NOT NULL"
	" );";

struct GitColumn {
	const char *name;
	const char *definition;
};

static const GitColumn GIT_COLUMNS[] = {
	{ "git_repository", "TEXT DEFAULT NULL" },
	{ "git_tracked",    "INTEGER DEFAULT NULL" },
	{ "git_status",     "TEXT DEFAULT NULL" },
};

static const char *SQL_IDX_HASH       = "CREATE INDEX IF NOT EXISTS idx_hash ON files(name_size_hash);";
static const char *SQL_IDX_FILENAME   = "CREATE INDEX IF NOT EXISTS idx_filename ON files(filename);";
static const char *SQL_IDX_DIR_ID     = "CREATE INDEX IF NOT EXISTS idx_dir_id ON files(dir_id);";
static const char *SQL_IDX_CATEGORY   = "CREATE INDEX IF NOT EXISTS idx_category ON files(category);";
static const char *SQL_IDX_PRIORITY   = "CREATE INDEX IF NOT EXISTS idx_priority ON files(priority);";
static const char *SQL_IDX_GITTRACKED = "CREATE INDEX IF NOT EXISTS idx_git_tracked ON files(git_tracked);";
static const char *SQL_IDX_FILES_DIR  = "CREATE INDEX IF NOT EXISTS idx_files_dir_id ON files(dir_id)";

static const char *SQL_DROP_VIEW = "DROP VIEW IF EXISTS v_files";

static const char *SQL_V_FILES =
	"CREATE VIEW v_files AS"
	"    SELECT"
	"        d.path || '/' || f.filename AS full_path,"
	"        f.filename,"
	"        f.size,"
	"        f.mtime,"
	"        f.name_size_hash,"
	"        f.category,"
	"        f.priority,"
	"        f.git_repository,"
	"        f.git_tracked,"
	"        f.git_status"
	"    FROM files f"
	"    JOIN directories d ON f.dir_id = d.id;";

static const char *SQL_INSERT_FILE =
	"INSERT INTO files ("
	"    dir_id, filename, size, mtime, name_size_hash,"
	"    git_repository, git_tracked, git_status"
	") VALUES (?, ?, ?, ?, ?, ?, ?, ?)";

static const char *SQL_DELETE_FILES_FOR_DIR = "DELETE FROM files WHERE dir_id = ?";
static const char *SQL_DELETE_DIR_STATE     = "DELETE FROM dir_state WHERE path = ?";
static const char *SQL_DELETE_DIRECTORY     = "DELETE FROM directories WHERE id = ?";

static const char *SQL_DIR_STATE_UPSERT =
	"INSERT OR REPLACE INTO dir_state (path, mtime, nfiles, subdirs, indexed_at)"
	" VALUES (?, ?, ?, ?, ?)";

static const char *SQL_SYSTEM_INFO_UPSERT =
	"INSERT OR REPLACE INTO system_info (key, value) VALUES (?, ?);";

// ---------------------------------------------------------------------------
// SqlCursor
// ---------------------------------------------------------------------------

SqlCursor::SqlCursor(void *s)
	: stmt(s)
{
}

SqlCursor::~SqlCursor()
{
	if(stmt)
		sqlite3_finalize((sqlite3_stmt *)stmt);
}

bool SqlCursor::Next()
{
	int rc = sqlite3_step((sqlite3_stmt *)stmt);
	return rc == SQLITE_ROW;
}

int SqlCursor::Columns() const
{
	return sqlite3_column_count((sqlite3_stmt *)stmt);
}

bool SqlCursor::IsNull(int col) const
{
	return sqlite3_column_type((sqlite3_stmt *)stmt, col) == SQLITE_NULL;
}

String SqlCursor::GetText(int col) const
{
	const uint8_t *t = sqlite3_column_text((sqlite3_stmt *)stmt, col);
	return t ? String((const char *)t) : String();
}

int SqlCursor::GetInt(int col) const
{
	return sqlite3_column_int((sqlite3_stmt *)stmt, col);
}

int64 SqlCursor::GetInt64(int col) const
{
	return sqlite3_column_int64((sqlite3_stmt *)stmt, col);
}

double SqlCursor::GetDouble(int col) const
{
	return sqlite3_column_double((sqlite3_stmt *)stmt, col);
}

// ---------------------------------------------------------------------------
// Database
// ---------------------------------------------------------------------------

Database::Database()
	: db(NULL)
{
}

Database::~Database()
{
	Close();
}

void Database::SetError(const String& context)
{
	sqlite3 *h = (sqlite3 *)db;
	error = context + ": " + (h ? String(sqlite3_errmsg(h)) : String("no connection"));
	LOG(error);
}

void *Database::Prepare(const char *sql)
{
	sqlite3_stmt *stmt = NULL;
	int rc = sqlite3_prepare_v2((sqlite3 *)db, sql, -1, &stmt, NULL);
	if(rc != SQLITE_OK) {
		SetError(String("Preparing: ") + String(sql).Left(120));
		if(stmt)
			sqlite3_finalize(stmt);
		return NULL;
	}
	return stmt;
}

void Database::BindText(void *stmt, int idx, const String& v)
{
	if(v.IsEmpty())
		sqlite3_bind_null((sqlite3_stmt *)stmt, idx);
	else
		sqlite3_bind_text((sqlite3_stmt *)stmt, idx, v, v.GetLength(), SQLITE_TRANSIENT);
}

void Database::BindNullableInt(void *stmt, int idx, int v)
{
	if(v < 0)
		sqlite3_bind_null((sqlite3_stmt *)stmt, idx);
	else
		sqlite3_bind_int((sqlite3_stmt *)stmt, idx, v);
}

bool Database::Exec(const char *sql)
{
	char *err = NULL;
	int rc = sqlite3_exec((sqlite3 *)db, sql, NULL, NULL, &err);
	if(rc != SQLITE_OK) {
		error = err ? String(err) : String(sqlite3_errmsg((sqlite3 *)db));
		LOG(error);
		if(err)
			sqlite3_free(err);
		return false;
	}
	return true;
}

bool Database::Query(const char *sql, const Function<void(SqlCursor&)>& row_cb)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(sql);
	if(!stmt)
		return false;
	SqlCursor cursor(stmt);
	while(cursor.Next())
		row_cb(cursor);
	return true;
}

bool Database::OpenReadOnly(const String& path)
{
	if(db)
		Close();
	int rc = sqlite3_open_v2(path, (sqlite3 **)&db, SQLITE_OPEN_READONLY, NULL);
	if(rc != SQLITE_OK) {
		SetError(String("Opening read-only ") + path);
		return false;
	}
	return true;
}

bool Database::Open(const String& path)
{
	if(db)
		Close();
	int rc = sqlite3_open_v2(path, (sqlite3 **)&db,
	                         SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
	if(rc != SQLITE_OK) {
		SetError(String("Opening ") + path);
		return false;
	}
	if(!Exec("PRAGMA journal_mode = WAL;") ||
	   !Exec("PRAGMA synchronous = NORMAL;") ||
	   !Exec("PRAGMA foreign_keys = ON;"))
		return false;

	if(!Exec(SQL_DIRECTORIES) || !Exec(SQL_SYSTEM_INFO) ||
	   !Exec(SQL_FILES) || !Exec(SQL_DIR_STATE))
		return false;

	// Older DBs predate the git-metadata columns; add them like the prototype.
	Vector<String> existing;
	bool ok = Query("PRAGMA table_info(files)", [&](SqlCursor& c) {
		existing.Add(c.GetText(1));
	});
	if(!ok)
		return false;
	for(int i = 0; i < (int)(sizeof(GIT_COLUMNS) / sizeof(GIT_COLUMNS[0])); i++) {
		bool found = false;
		for(int j = 0; j < existing.GetCount(); j++)
			found = found || existing[j] == GIT_COLUMNS[i].name;
		if(found)
			continue;
		if(!Exec(String("ALTER TABLE files ADD COLUMN ") +
		         GIT_COLUMNS[i].name + " " + GIT_COLUMNS[i].definition))
			return false;
	}

	if(!Exec(SQL_IDX_HASH) || !Exec(SQL_IDX_FILENAME) ||
	   !Exec(SQL_IDX_DIR_ID) || !Exec(SQL_IDX_CATEGORY) ||
	   !Exec(SQL_IDX_PRIORITY) || !Exec(SQL_IDX_GITTRACKED))
		return false;

	if(!Exec(SQL_DROP_VIEW) || !Exec(SQL_V_FILES))
		return false;

	return true;
}

void Database::Close()
{
	if(db) {
		sqlite3_close((sqlite3 *)db);
		db = NULL;
	}
	dir_cache.Clear();
}

int Database::GetOrCreateDirId(const String& path)
{
	int *cached = dir_cache.FindPtr(path);
	if(cached)
		return *cached;

	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare("SELECT id FROM directories WHERE path = ?");
	if(!stmt)
		return 0;
	sqlite3_bind_text(stmt, 1, path, path.GetLength(), SQLITE_TRANSIENT);
	int dir_id = 0;
	if(sqlite3_step(stmt) == SQLITE_ROW)
		dir_id = sqlite3_column_int64(stmt, 0);
	sqlite3_finalize(stmt);

	if(dir_id == 0) {
		stmt = (sqlite3_stmt *)Prepare("INSERT INTO directories (path) VALUES (?)");
		if(!stmt)
			return 0;
		sqlite3_bind_text(stmt, 1, path, path.GetLength(), SQLITE_TRANSIENT);
		if(sqlite3_step(stmt) != SQLITE_DONE) {
			SetError("Inserting directory " + path);
			sqlite3_finalize(stmt);
			return 0;
		}
		dir_id = (int)sqlite3_last_insert_rowid((sqlite3 *)db);
		sqlite3_finalize(stmt);
	}
	dir_cache.Add(path, dir_id);
	return dir_id;
}

static void BindFileRow(sqlite3_stmt *stmt, const FileRow& r)
{
	sqlite3_bind_int64(stmt, 1, r.dir_id);
	sqlite3_bind_text(stmt, 2, r.filename, r.filename.GetLength(), SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 3, r.size);
	sqlite3_bind_int64(stmt, 4, r.mtime);
	sqlite3_bind_int64(stmt, 5, r.name_size_hash);
	if(r.git_repository.IsEmpty())
		sqlite3_bind_null(stmt, 6);
	else
		sqlite3_bind_text(stmt, 6, r.git_repository, r.git_repository.GetLength(), SQLITE_TRANSIENT);
	if(r.git_tracked < 0)
		sqlite3_bind_null(stmt, 7);
	else
		sqlite3_bind_int(stmt, 7, r.git_tracked);
	if(r.git_status.IsEmpty())
		sqlite3_bind_null(stmt, 8);
	else
		sqlite3_bind_text(stmt, 8, r.git_status, r.git_status.GetLength(), SQLITE_TRANSIENT);
}

void Database::AddFilesBatch(const Vector<FileRow>& rows)
{
	if(rows.IsEmpty())
		return;
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_INSERT_FILE);
	if(!stmt)
		return;
	Exec("BEGIN");
	for(int i = 0; i < rows.GetCount(); i++) {
		sqlite3_reset(stmt);
		sqlite3_clear_bindings(stmt);
		BindFileRow(stmt, rows[i]);
		if(sqlite3_step(stmt) != SQLITE_DONE) {
			SetError("Inserting file row");
			break;
		}
	}
	Exec("COMMIT");
	sqlite3_finalize(stmt);
}

void Database::ReplaceFilesForDir(int dir_id, const Vector<FileRow>& rows, int batch_size)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_DELETE_FILES_FOR_DIR);
	if(!stmt)
		return;
	sqlite3_bind_int64(stmt, 1, dir_id);
	if(sqlite3_step(stmt) != SQLITE_DONE)
		SetError("Deleting old files rows for dir");
	sqlite3_finalize(stmt);

	AddFilesBatch(rows);
}

void Database::PrunePaths(const Vector<int>& dir_ids, const Vector<String>& dir_paths)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_DELETE_FILES_FOR_DIR);
	if(stmt) {
		for(int i = 0; i < dir_ids.GetCount(); i++) {
			sqlite3_reset(stmt);
			sqlite3_clear_bindings(stmt);
			sqlite3_bind_int64(stmt, 1, dir_ids[i]);
			sqlite3_step(stmt);
		}
		sqlite3_finalize(stmt);
	}

	stmt = (sqlite3_stmt *)Prepare(SQL_DELETE_DIR_STATE);
	if(stmt) {
		for(int i = 0; i < dir_paths.GetCount(); i++) {
			sqlite3_reset(stmt);
			sqlite3_clear_bindings(stmt);
			sqlite3_bind_text(stmt, 1, dir_paths[i], dir_paths[i].GetLength(), SQLITE_TRANSIENT);
			sqlite3_step(stmt);
		}
		sqlite3_finalize(stmt);
	}

	stmt = (sqlite3_stmt *)Prepare(SQL_DELETE_DIRECTORY);
	if(stmt) {
		for(int i = 0; i < dir_ids.GetCount(); i++) {
			sqlite3_reset(stmt);
			sqlite3_clear_bindings(stmt);
			sqlite3_bind_int64(stmt, 1, dir_ids[i]);
			sqlite3_step(stmt);
		}
		sqlite3_finalize(stmt);
	}
}

bool Database::GetDirState(const String& path, int64& mtime, int& nfiles, int& subdirs)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare("SELECT mtime, nfiles, subdirs FROM dir_state WHERE path = ?");
	if(!stmt)
		return false;
	sqlite3_bind_text(stmt, 1, path, path.GetLength(), SQLITE_TRANSIENT);
	bool found = sqlite3_step(stmt) == SQLITE_ROW;
	if(found) {
		mtime   = sqlite3_column_int64(stmt, 0);
		nfiles  = sqlite3_column_int(stmt, 1);
		subdirs = sqlite3_column_int(stmt, 2);
	}
	sqlite3_finalize(stmt);
	return found;
}

void Database::SetDirState(const String& path, int64 mtime, int nfiles, int subdirs, int64 indexed_at)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_DIR_STATE_UPSERT);
	if(!stmt)
		return;
	sqlite3_bind_text(stmt, 1, path, path.GetLength(), SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, mtime);
	sqlite3_bind_int64(stmt, 3, nfiles);
	sqlite3_bind_int64(stmt, 4, subdirs);
	sqlite3_bind_int64(stmt, 5, indexed_at);
	if(sqlite3_step(stmt) != SQLITE_DONE)
		SetError("Setting dir_state for " + path);
	sqlite3_finalize(stmt);
}

void Database::SetDirStateMany(const Vector<DirStateRow>& rows)
{
	if(rows.IsEmpty())
		return;
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_DIR_STATE_UPSERT);
	if(!stmt)
		return;
	Exec("BEGIN");
	for(int i = 0; i < rows.GetCount(); i++) {
		sqlite3_reset(stmt);
		sqlite3_clear_bindings(stmt);
		const DirStateRow& r = rows[i];
		sqlite3_bind_text(stmt, 1, r.path, r.path.GetLength(), SQLITE_TRANSIENT);
		sqlite3_bind_int64(stmt, 2, r.mtime);
		sqlite3_bind_int64(stmt, 3, r.nfiles);
		sqlite3_bind_int64(stmt, 4, r.subdirs);
		sqlite3_bind_int64(stmt, 5, r.indexed_at);
		if(sqlite3_step(stmt) != SQLITE_DONE) {
			SetError("Bulk dir_state upsert");
			break;
		}
	}
	Exec("COMMIT");
	sqlite3_finalize(stmt);
}

Vector<String> Database::GetDirStatePaths()
{
	Vector<String> result;
	Query("SELECT path FROM dir_state", [&](SqlCursor& c) {
		result.Add(c.GetText(0));
	});
	return result;
}

void Database::DeleteDirStatePaths(const Vector<String>& paths)
{
	if(paths.IsEmpty())
		return;
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_DELETE_DIR_STATE);
	if(!stmt)
		return;
	for(int i = 0; i < paths.GetCount(); i++) {
		sqlite3_reset(stmt);
		sqlite3_clear_bindings(stmt);
		sqlite3_bind_text(stmt, 1, paths[i], paths[i].GetLength(), SQLITE_TRANSIENT);
		sqlite3_step(stmt);
	}
	sqlite3_finalize(stmt);
}

void Database::EnsureFilesDirIndex()
{
	Exec(SQL_IDX_FILES_DIR);
}

Vector<DirPathRef> Database::GetAllDirectoryPaths()
{
	Vector<DirPathRef> result;
	Query("SELECT id, path FROM directories", [&](SqlCursor& c) {
		DirPathRef ref;
		ref.id = c.GetInt(0);
		ref.path = c.GetText(1);
		result.Add(ref);
	});
	return result;
}

bool Database::DirStateEmpty()
{
	bool empty = false;
	Query("SELECT COUNT(*) FROM dir_state", [&](SqlCursor& c) {
		empty = c.GetInt64(0) == 0;
	});
	return empty;
}

bool Database::HasDirectories()
{
	bool has = false;
	Query("SELECT COUNT(*) FROM directories", [&](SqlCursor& c) {
		has = c.GetInt64(0) > 0;
	});
	return has;
}

void Database::SaveSystemInfo(const String& key, const String& value)
{
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare(SQL_SYSTEM_INFO_UPSERT);
	if(!stmt)
		return;
	sqlite3_bind_text(stmt, 1, key, key.GetLength(), SQLITE_TRANSIENT);
	sqlite3_bind_text(stmt, 2, value, value.GetLength(), SQLITE_TRANSIENT);
	if(sqlite3_step(stmt) != SQLITE_DONE)
		SetError("Saving system_info " + key);
	sqlite3_finalize(stmt);
}

String Database::GetSystemInfo(const String& key)
{
	String value;
	sqlite3_stmt *stmt = (sqlite3_stmt *)Prepare("SELECT value FROM system_info WHERE key = ?");
	if(!stmt)
		return value;
	sqlite3_bind_text(stmt, 1, key, key.GetLength(), SQLITE_TRANSIENT);
	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const uint8_t *t = sqlite3_column_text(stmt, 0);
		if(t)
			value = (const char *)t;
	}
	sqlite3_finalize(stmt);
	return value;
}

}

}