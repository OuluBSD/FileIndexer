#include "FileIndexCli.h"

#include <sys/stat.h>
#include <stdio.h>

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

	String db_file = opt.db.IsEmpty() ? "index_" + cpu_model + ".db" : opt.db;
	Cout() << "Using database: " << db_file << "\n";

	// Machine metadata first, like the prototype (mount/SMART info added later).
	{
		Database meta;
		if(!meta.Open(db_file)) {
			Cerr() << "Cannot open database " << db_file << ": " << meta.GetError() << "\n";
			Exit(1);
		}
		meta.SaveSystemInfo("cpu_model", cpu_model);
		if(!opt.machine_name.IsEmpty())
			meta.SaveSystemInfo("machine_name", opt.machine_name);
		if(opt.machine_alias.GetCount() > 0) {
			Vector<String> quoted;
			for(int i = 0; i < opt.machine_alias.GetCount(); i++)
				quoted.Add("\"" + opt.machine_alias[i] + "\"");
			meta.SaveSystemInfo("machine_aliases", "[" + Join(quoted, ", ") + "]");
		}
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