#include "FileIndexCli.h"

#include <stdio.h>
#include <string.h>

// Case-insensitive substring search (this Core's String has no ICase helper).
static int FindIC(const String& s, const char *token)
{
	int n = strlen(token);
	for(int i = 0; i + n <= s.GetLength(); i++) {
		bool ok = true;
		for(int j = 0; j < n; j++) {
			char a = s[i + j], b = token[j];
			if(a >= 'A' && a <= 'Z') a += 32;
			if(b >= 'A' && b <= 'Z') b += 32;
			if(a != b) { ok = false; break; }
		}
		if(ok)
			return i;
	}
	return -1;
}

static void RemoveICall(String& s, const char *token)
{
	int n = strlen(token);
	for(;;) {
		int pos = FindIC(s, token);
		if(pos < 0)
			break;
		s = s.Left(pos) + s.Mid(pos + n);
	}
}

static String TrimWS(const String& s)
{
	int a = 0;
	while(a < s.GetLength() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
		a++;
	int b = s.GetLength();
	while(b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
		b--;
	return s.Mid(a, b - a);
}

// Port of the prototype's utils.get_cpu_model(): reads the Linux CPU model
// string, strips marketing noise, and joins the remainder with '-' to form a
// short machine identifier used in the default DB name (index_<id>.db).
String GetCpuModelId()
{
	String cpu_name;

	FILE *f = fopen("/proc/cpuinfo", "r");
	if(f) {
		char line[512];
		while(fgets(line, sizeof(line), f)) {
			String l(line);
			int c = FindIC(l, "model name");
			if(c >= 0) {
				cpu_name = TrimWS(l.Mid(c + strlen("model name")));
				break; // prototype takes the first match
			}
		}
		fclose(f);
	}

	if(cpu_name.IsEmpty())
		cpu_name = "Unknown-CPU";

	// Strip marketing tokens (case-insensitive), like the prototype's regexes.
	static const char *NOISE[] = {
		"(R)", "(TM)", "Processor", "Six-Core", "Eight-Core", "Quad-Core",
		"Dual-Core", "CPU", "altivec supported", "with Radeon Graphics",
	};
	for(int i = 0; i < (int)(sizeof(NOISE) / sizeof(NOISE[0])); i++)
		RemoveICall(cpu_name, NOISE[i]);

	// Non [a-zA-Z0-9-_] characters become spaces; words are joined with '-'.
	String cleaned;
	for(int i = 0; i < cpu_name.GetLength(); i++) {
		char ch = cpu_name[i];
		bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
		          (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
		cleaned += ok ? ch : ' ';
	}

	Vector<String> parts = Split(cleaned, ' ');
	String res;
	for(int i = 0; i < parts.GetCount(); i++) {
		if(parts[i].IsEmpty())
			continue;
		if(res.GetCount() > 0)
			res += '-';
		res += parts[i];
	}

	if(res.Find("AMD") >= 0 && res.Find("6300") >= 0)
		return "AMD-FX6300"; // prototype special case
	return res.IsEmpty() ? String("Unknown-CPU") : res;
}