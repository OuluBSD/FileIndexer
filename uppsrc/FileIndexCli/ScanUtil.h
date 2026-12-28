#ifndef __FileIndexCli_ScanUtil_h__
#define __FileIndexCli_ScanUtil_h__

#include <Core/Core.h>

using namespace Upp;

// Lexical normalization matching os.path.normcase(os.path.normpath(os.path.abspath(p)))
// on POSIX (no Windows drive-letter quirks yet).
String NormalizePath(const String& p);

// True when raw_path equals an exclude or lies under it (excludes must be normalized).
bool IsExcluded(const String& raw_path, const Vector<String>& excludes_norm);

struct DirListing {
	Vector<String> files;   // non-directory entries after follow-classification
	Vector<String> subdirs; // real subdirectories only (recursable)
};

// Reads one directory; symlink-to-dir entries appear in neither list (os.walk
// semantics: listed as dirnames but never descended/indexed as files).
bool ListDir(const String& path, DirListing& out);

// The prototype's default system excludes when walking trees.
Vector<String> SystemExcludes();

#endif