#ifndef __FileIndex_FileIndex_h__
#define __FileIndex_FileIndex_h__

#include <Core/Core.h>

namespace Upp {

namespace FileIndex {

// Duplicate-detection key, byte-compatible with the Python prototype's
// utils.compute_filename_size_hash(): CRC32 (zlib polynomial) over the UTF-8
// string "{filename}:{size}", packed as (crc << 32) | (size & 0xFFFFFFFF)
// and reinterpreted as a signed 64-bit integer. File contents are never hashed.
int64 HashNameSize(const char *utf8_filename, int64 size);

// Streaming CRC32 (zlib polynomial, reflected, init/xor 0xFFFFFFFF).
uint32 Crc32Zlib(const void *data, size_t len);

struct FileRow : MoveableAndDeepCopyOption<FileRow> {
	int     dir_id;         // FK -> directories.id
	String  filename;
	int64   size;
	int64   mtime;
	int64   name_size_hash;
	String  category;       // empty  => SQL NULL
	String  priority;       // empty  => SQL NULL
	String  git_repository; // empty  => SQL NULL
	int     git_tracked;    // -1 => SQL NULL, otherwise 0/1
	String  git_status;     // empty  => SQL NULL
};

struct DirStateRow : MoveableAndDeepCopyOption<DirStateRow> {
	String path;
	int64  mtime;
	int    nfiles;
	int    subdirs;
	int64  indexed_at;
};

struct DirPathRef : MoveableAndDeepCopyOption<DirPathRef> {
	int    id;
	String path;
};

// Read-only cursor over one SELECT result set, handed to Query() callbacks.
class SqlCursor {
public:
	explicit SqlCursor(void *stmt);
	~SqlCursor();

	bool    Next();
	int     Columns() const;
	bool    IsNull(int col) const;
	String  GetText(int col) const;
	int     GetInt(int col) const;
	int64   GetInt64(int col) const;
	double  GetDouble(int col) const;

private:
	void *stmt;
};

// Per-machine index database. Schema mirrors the Python prototype exactly so
// existing index_<machine>.db files can be read and updated interchangeably.
class Database {
public:
	Database();
	~Database();

	// Open or create the DB file, apply PRAGMAs (WAL, synchronous=NORMAL,
	// foreign_keys=ON) and ensure the full prototype schema (tables, view,
	// indexes, git-column ALTERs for older DBs).
	bool Open(const String& path);

	// Open an existing DB strictly read-only: no PRAGMAs, no schema changes —
	// safe for analysis tools pointed at archive databases.
	bool OpenReadOnly(const String& path);
	void Close();
	bool   IsOpen() const          { return db != NULL; }
	String GetError() const        { return error; }

	int         GetOrCreateDirId(const String& path);
	void        AddFilesBatch(const Vector<FileRow>& rows);
	void        ReplaceFilesForDir(int dir_id, const Vector<FileRow>& rows, int batch_size = 5000);
	void        PrunePaths(const Vector<int>& dir_ids, const Vector<String>& dir_paths);

	bool        GetDirState(const String& path, int64& mtime, int& nfiles, int& subdirs);
	void        SetDirState(const String& path, int64 mtime, int nfiles, int subdirs, int64 indexed_at);
	void        SetDirStateMany(const Vector<DirStateRow>& rows);
	Vector<String> GetDirStatePaths();
	void        DeleteDirStatePaths(const Vector<String>& paths);
	void        EnsureFilesDirIndex();
	Vector<DirPathRef> GetAllDirectoryPaths();
	bool        DirStateEmpty();
	bool        HasDirectories();

	void        SaveSystemInfo(const String& key, const String& value);
	String      GetSystemInfo(const String& key);

	// Statement without results; false on error (see GetError()).
	bool Exec(const char *sql);

	// Run one SELECT, invoking cb(row) per result row. False on error.
	bool Query(const char *sql, const Function<void(SqlCursor&)>& row_cb);

private:
	void  SetError(const String& context);
	void *Prepare(const char *sql);
	void  BindText(void *stmt, int idx, const String& v);   // empty => NULL
	void  BindNullableInt(void *stmt, int idx, int v);      // -1 => NULL

	void   *db;   // opaque sqlite3* handle
	String  error;
	VectorMap<String, int> dir_cache;
};

}

}

#endif