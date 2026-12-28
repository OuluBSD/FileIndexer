#ifndef __FileIndexCli_FileIndexCli_h__
#define __FileIndexCli_FileIndexCli_h__

#include <Core/Core.h>
#include <FileIndex/FileIndex.h>

using namespace Upp;
using namespace Upp::FileIndex;

// Cleaned machine identifier derived from the CPU model (e.g. "AMD-FX6300"),
// mirroring the prototype's utils.get_cpu_model().
String GetCpuModelId();

struct CliOptions {
	Vector<String> paths;
	String         db;
	Vector<String> excludes;
	String         machine_name;
	Vector<String> machine_alias;
	bool           update = false;
};

// Parses command line (without program name) like the prototype's argparse
// surface; exits(2) with usage on errors.
CliOptions ParseArgs(const Vector<String>& args);

// Full scan: port of the prototype's indexer.index_paths().
void RunFullScan(Database& db, const Vector<String>& paths, const Vector<String>& excludes);

// Incremental update: port of indexer.update_paths() (implemented in Update.cpp).
void RunIncrementalUpdate(Database& db, const Vector<String>& paths, const Vector<String>& excludes);

#endif