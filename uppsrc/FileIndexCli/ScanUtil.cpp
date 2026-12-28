#include "ScanUtil.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>

String NormalizePath(const String& p)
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

bool IsExcluded(const String& raw_path, const Vector<String>& excludes_norm)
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

bool ListDir(const String& path, DirListing& out)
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
		bool follows_to_dir = false;
		if(S_ISLNK(st_l.st_mode))
			follows_to_dir = (stat(full, &st_f) == 0) && S_ISDIR(st_f.st_mode);

		if(is_dir_raw)
			out.subdirs.Add(full);
		else if(!follows_to_dir)
			out.files.Add(full);
	}
	closedir(d);
	return true;
}

Vector<String> SystemExcludes()
{
	static const char *SYSTEM_EXCLUDES[] = { "/proc", "/sys", "/dev", "/run", "/tmp", "/lost+found" };
	Vector<String> res;
	for(int i = 0; i < (int)(sizeof(SYSTEM_EXCLUDES) / sizeof(SYSTEM_EXCLUDES[0])); i++)
		res.Add(SYSTEM_EXCLUDES[i]);
	return res;
}