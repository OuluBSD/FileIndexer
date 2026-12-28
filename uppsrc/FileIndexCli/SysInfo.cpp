#include "FileIndexCli.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <string>

static std::string LowerAscii(const String& s)
{
	std::string r(s.Begin(), s.GetLength());
	for(size_t i = 0; i < r.size(); i++)
		if(r[i] >= 'A' && r[i] <= 'Z')
			r[i] += 32;
	return r;
}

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

// Runs a command and captures its stdout (best effort, empty on failure).
static String CaptureOutput(const char *cmd)
{
	String out;
	FILE *f = popen(cmd, "r");
	if(!f)
		return out;
	char buf[4096];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0)
		out.Cat(buf, (int)n);
	pclose(f);
	return out;
}

// Port of utils.get_mount_info() (Linux branch): lsblk overview + df -hT.
static String GetMountInfo()
{
	Vector<String> info;
	String lsblk = TrimWS(CaptureOutput("lsblk -o NAME,SIZE,FSTYPE,MOUNTPOINT,LABEL,UUID 2>/dev/null"));
	if(!lsblk.IsEmpty()) {
		info.Add("--- lsblk ---");
		info.Add(lsblk);
	}
	String df = TrimWS(CaptureOutput("df -hT 2>/dev/null"));
	if(!df.IsEmpty()) {
		info.Add("\n--- df -hT ---");
		info.Add(df);
	}
	if(info.IsEmpty())
		return "Not available";
	String res;
	for(int i = 0; i < info.GetCount(); i++) {
		if(i > 0)
			res += '\n';
		res += info[i];
	}
	return res;
}

// Port of utils.get_hardware_identity() (Linux branch).
static void AddHardwareIdentity(Database& db)
{
	char host[256] = {0};
	if(gethostname(host, sizeof(host) - 1) == 0)
		db.SaveSystemInfo("hostname", String(host));

	static const struct { const char *key; const char *path; } DMI[] = {
		{ "hardware_serial", "/sys/class/dmi/id/product_serial" },
		{ "hardware_uuid",   "/sys/class/dmi/id/product_uuid"   },
	};
	for(int i = 0; i < (int)(sizeof(DMI) / sizeof(DMI[0])); i++) {
		FILE *f = fopen(DMI[i].path, "r");
		if(!f)
			continue;
		char buf[128];
		String value;
		if(fgets(buf, sizeof(buf), f))
			value = TrimWS(String(buf));
		fclose(f);
		std::string low = LowerAscii(value);
		if(!value.IsEmpty() && low != "none" && low != "default string" && low != "0")
			db.SaveSystemInfo(DMI[i].key, value);
	}
}

// Port of utils.get_smart_info() (Linux branch): smartctl -H per physical disk.
static String GetSmartInfo()
{
	Vector<String> info;
	String disks = CaptureOutput("lsblk -dno NAME,TYPE 2>/dev/null");
	Vector<String> lines = Split(disks, '\n');
	for(int i = 0; i < lines.GetCount(); i++) {
		Vector<String> parts = Split(lines[i], ' ', false);
		if(parts.GetCount() < 2 || parts[1] != "disk")
			continue;
		String dev = "/dev/" + parts[0];
		String smart = TrimWS(CaptureOutput(String("smartctl -H ") + dev + " 2>/dev/null"));
		if(!smart.IsEmpty()) {
			info.Add("--- S.M.A.R.T. " + dev + " ---");
			info.Add(smart);
		}
	}
	if(info.IsEmpty())
		return "No S.M.A.R.T. info available (requires smartctl/root privileges)";
	String res;
	for(int i = 0; i < info.GetCount(); i++) {
		if(i > 0)
			res += "\n\n";
		res += info[i];
	}
	return res;
}

void CaptureSystemInfo(Database& db, const String& cpu_model,
                       const String& machine_name, const Vector<String>& machine_alias)
{
	db.SaveSystemInfo("cpu_model", cpu_model);
	AddHardwareIdentity(db);
	if(!machine_name.IsEmpty())
		db.SaveSystemInfo("machine_name", machine_name);
	if(machine_alias.GetCount() > 0) {
		Vector<String> quoted;
		for(int i = 0; i < machine_alias.GetCount(); i++)
			quoted.Add("\"" + machine_alias[i] + "\"");
		db.SaveSystemInfo("machine_aliases", "[" + Join(quoted, ", ") + "]");
	}
	db.SaveSystemInfo("mount_info", GetMountInfo());
	db.SaveSystemInfo("smart_info", GetSmartInfo());
}