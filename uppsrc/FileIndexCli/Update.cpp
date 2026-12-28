#include "FileIndexCli.h"

// Incremental update mode — implemented fully in the next task; kept as an
// explicit failure so --update can never silently do a full re-index.
void RunIncrementalUpdate(Database& db, const Vector<String>& paths, const Vector<String>& excludes)
{
	(void)db;
	(void)paths;
	(void)excludes;
	Cout() << "--update is not implemented yet in this build\n";
	Exit(1);
}