#include "FileIndexCli.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <stdlib.h>
#include <stdio.h>

// Create the directory holding the given file path, component by component.
static void EnsureDirectoryFor(const String& file_path)
{
	int q = file_path.ReverseFind('/');
	if(q <= 0)
		return;
	String dir = file_path.Mid(0, q);
	while(dir.GetLength() > 1 && dir[dir.GetLength() - 1] == '/')
		dir = dir.Left(dir.GetLength() - 1);
	for(int i = 1; i < dir.GetLength(); i++) {
		if(dir[i] == '/') {
			String prefix = dir.Mid(0, i);
			struct stat st;
			if(stat(prefix, &st) != 0)
				mkdir(prefix, 0755);
		}
	}
	struct stat st;
	if(stat(dir, &st) != 0)
		mkdir(dir, 0755);
}

// Default database placement (fleet rollout convention):
//   --db CLI argument                          (highest priority)
//   $FILEINDEX_DB                              (exact file path override)
//   $FILEINDEX_DB_DIR/index_<cpu-model>.db     (directory override)
//   $HOME/.filedb/index_<cpu-model>.db         (automatic default)
// The auto-placed directory is created when missing. Env vars can be exported
// from the shell rc (e.g. ~/.bashrc) per operator preference.
static String ResolveDbFile(const CliOptions& opt, const String& cpu_model)
{
	if(!opt.db.IsEmpty())
		return opt.db;

	const char *full = getenv("FILEINDEX_DB");
	if(full && *full)
		return String(full);

	String dir;
	const char *dir_env = getenv("FILEINDEX_DB_DIR");
	if(dir_env && *dir_env) {
		dir = String(dir_env);
	}
	else {
		const char *home = getenv("HOME");
		dir = String(home && *home ? home : ".") + "/.filedb";
	}
	while(dir.GetLength() > 1 && dir[dir.GetLength() - 1] == '/')
		dir = dir.Left(dir.GetLength() - 1);

	EnsureDirectoryFor(dir + "/x");
	return dir + "/index_" + cpu_model + ".db";
}

static void Usage()
{
	Cerr() <<
		"Usage: FileIndexCli [options]\n"
		"  --paths P1 P2 ...      paths to index (default: /mnt/hd0..9, fallback /mnt)\n"
		"  --db FILE              SQLite database file (default: index_<cpu-model>.db)\n"
		"  --exclude P1 P2 ...    directory paths to skip\n"
		"  --machine-name NAME    primary machine name stored in system_info\n"
		"  --machine-alias A ...  additional machine names/aliases (stored as JSON)\n"
		"  --update               incremental update of an existing database\n";
}

static bool Exists(const String& path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

CliOptions ParseArgs(const Vector<String>& args)
{
	CliOptions opt;
	int i = 0;
	while(i < args.GetCount()) {
		String a = args[i];
		if(a == "--paths") {
			while(i + 1 < args.GetCount() && args[i + 1][0] != '-')
				opt.paths.Add(args[++i]);
		}
		else if(a == "--db") {
			if(i + 1 >= args.GetCount()) { Cerr() << "--db needs a value\n"; Usage(); Exit(2); }
			opt.db = args[++i];
		}
		else if(a == "--exclude") {
			while(i + 1 < args.GetCount() && args[i + 1][0] != '-')
				opt.excludes.Add(args[++i]);
		}
		else if(a == "--machine-name") {
			if(i + 1 >= args.GetCount()) { Cerr() << "--machine-name needs a value\n"; Usage(); Exit(2); }
			opt.machine_name = args[++i];
		}
		else if(a == "--machine-alias") {
			while(i + 1 < args.GetCount() && args[i + 1][0] != '-')
				opt.machine_alias.Add(args[++i]);
		}
		else if(a == "--update") {
			opt.update = true;
		}
		else {
			Cerr() << "Unknown option: " << a << "\n";
			Usage();
			Exit(2);
		}
		i++;
	}
	return opt;
}

CONSOLE_APP_MAIN
{
	CliOptions opt = ParseArgs(CommandLine());

	String cpu_model = GetCpuModelId();
	Cout() << "Detected processor id: " << cpu_model << "\n";

	String db_file = ResolveDbFile(opt, cpu_model);
	EnsureDirectoryFor(db_file); // covers --db / $FILEINDEX_DB pointing into missing dirs
	Cout() << "Using database: " << db_file << "\n";

	// Machine metadata first, like the prototype.
	{
		Database meta;
		if(!meta.Open(db_file)) {
			Cerr() << "Cannot open database " << db_file << ": " << meta.GetError() << "\n";
			Exit(1);
		}
		CaptureSystemInfo(meta, cpu_model, opt.machine_name, opt.machine_alias);
		if(opt.update) {
			RunIncrementalUpdate(meta, opt.paths, opt.excludes);
		}
		else {
			if(opt.paths.GetCount() > 0) {
				RunFullScan(meta, opt.paths, opt.excludes);
			}
			else {
				Vector<String> defaults;
				for(int i = 0; i < 10; i++) {
					String p = "/mnt/hd" + AsString(i);
					if(Exists(p))
						defaults.Add(p);
				}
				if(defaults.IsEmpty())
					defaults.Add("/mnt");
				RunFullScan(meta, defaults, opt.excludes);
			}
		}
	}
}