#include "helpers.h"

#include <algorithm> 
#include <functional> 
#include <cctype>
#include <random>

#include "config/ActiveSettings.h"

#include <boost/random/uniform_int.hpp>

#include <zlib.h>


#if BOOST_OS_WINDOWS
#include <TlHelp32.h>
#endif

std::string& ltrim(std::string& str, const std::string& chars)
{
	str.erase(0, str.find_first_not_of(chars));
	return str;
}

std::string& rtrim(std::string& str, const std::string& chars)
{
	str.erase(str.find_last_not_of(chars) + 1);
	return str;
}

std::string& trim(std::string& str, const std::string& chars)
{
	return ltrim(rtrim(str, chars), chars);
}


std::string_view& ltrim(std::string_view& str, const std::string& chars)
{
	str.remove_prefix(std::min(str.find_first_not_of(chars), str.size()));
	return str;
}
std::string_view& rtrim(std::string_view& str, const std::string& chars)
{
	str.remove_suffix(std::max(str.size() - str.find_last_not_of(chars) - 1, (size_t)0));
	return str;
}
std::string_view& trim(std::string_view& str, const std::string& chars)
{
	return ltrim(rtrim(str, chars), chars);
}

#if BOOST_OS_WINDOWS

std::string GetSystemErrorMessage(DWORD error_code)
{
	if(error_code == ERROR_SUCCESS)
		return {};

	LPSTR lpMsgBuf = nullptr;
	FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error_code, 0, (LPSTR)&lpMsgBuf, 0, nullptr);
	if (lpMsgBuf)
	{
		std::string str = fmt::format("{}: {}", _tr("Error"), lpMsgBuf); // TRANSLATE
		LocalFree(lpMsgBuf);
		return str;
	}

	return fmt::format("{}: {:#x}", _tr("Error code"), error_code);
}

std::string GetSystemErrorMessage()
{
	return GetSystemErrorMessage(GetLastError());
}

#else

std::string GetSystemErrorMessage()
{
	return "";
}

#endif

std::string GetSystemErrorMessage(const std::exception& ex)
{
	const std::string msg = GetSystemErrorMessage();
	if(msg.empty())
		return ex.what();

	return fmt::format("{}\n{}",msg, ex.what());
}

std::string GetSystemErrorMessage(const std::error_code& ec)
{
	const std::string msg = GetSystemErrorMessage();
	if(msg.empty())
		return ec.message();

	return fmt::format("{}\n{}",msg, ec.message());
}

#if BOOST_OS_WINDOWS
const DWORD MS_VC_EXCEPTION = 0x406D1388;
#pragma pack(push,8)
typedef struct tagTHREADNAME_INFO
{
	DWORD dwType; // Must be 0x1000.
	LPCSTR szName; // Pointer to name (in user addr space).
	DWORD dwThreadID; // Thread ID (-1=caller thread).
	DWORD dwFlags; // Reserved for future use, must be zero.
} THREADNAME_INFO;
#pragma pack(pop)
#endif

void SetThreadName(const char* name)
{
#if BOOST_OS_WINDOWS
	using SetThreadDescription_t = HRESULT (*)(HANDLE hThread, PCWSTR lpThreadDescription);
	static SetThreadDescription_t pSetThreadDescription = nullptr;
	if (!pSetThreadDescription)
		pSetThreadDescription = (SetThreadDescription_t)GetProcAddress(LoadLibraryW(L"Kernel32.dll"), "SetThreadDescription");
	if (pSetThreadDescription)
	{
		size_t len = strlen(name) * 2 + 1;
		auto threadDescription = new wchar_t[len];
		if (boost::nowide::widen(threadDescription, len, name))
			pSetThreadDescription(GetCurrentThread(), threadDescription);
		delete[] threadDescription;
	}
#ifdef _MSC_VER
	THREADNAME_INFO info;
	info.dwType = 0x1000;
	info.szName = name;
	info.dwThreadID = GetCurrentThreadId();
	info.dwFlags = 0;
#pragma warning(push)
#pragma warning(disable: 6320 6322)
	__try {
		RaiseException(MS_VC_EXCEPTION, 0, sizeof(info) / sizeof(ULONG_PTR), (ULONG_PTR*)&info);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
	}
#pragma warning(pop)
#endif
#elif BOOST_OS_MACOS
	pthread_setname_np(name);
#else
	if(std::strlen(name) > 15)
		cemuLog_log(LogType::Force, "Truncating thread name {} because it was longer than 15 characters", name);
	pthread_setname_np(pthread_self(), std::string{name}.substr(0,15).c_str());
#endif
}

#if defined(__ANDROID__) || BOOST_OS_LINUX
#include <sched.h>
#include <fstream>
#include <mutex>

namespace
{
	struct CoreClassMasks
	{
		cpu_set_t performance;
		cpu_set_t background;
		bool valid = false;
	};

	const CoreClassMasks& GetCoreClassMasks()
	{
		static CoreClassMasks masks;
		static std::once_flag once;
		std::call_once(once, []()
		{
			CPU_ZERO(&masks.performance);
			CPU_ZERO(&masks.background);
			std::vector<uint64> maxFreq;
			for (int i = 0; i < CPU_SETSIZE; i++)
			{
				std::ifstream f(fmt::format("/sys/devices/system/cpu/cpu{}/cpufreq/cpuinfo_max_freq", i));
				uint64 freq = 0;
				if (!(f >> freq))
					break;
				maxFreq.push_back(freq);
			}
			if (maxFreq.size() < 4)
				return;
			uint64 minFreq = *std::min_element(maxFreq.begin(), maxFreq.end());
			uint64 maxF = *std::max_element(maxFreq.begin(), maxFreq.end());
			if (minFreq == maxF)
				return; // symmetric CPU
			uint32 numFast = 0;
			for (size_t i = 0; i < maxFreq.size(); i++)
			{
				if (maxFreq[i] > minFreq)
				{
					CPU_SET((int)i, &masks.performance);
					numFast++;
				}
				else
					CPU_SET((int)i, &masks.background);
			}
			masks.valid = numFast >= 2 && numFast < maxFreq.size();
		});
		return masks;
	}
}

void SetThreadCoreClass(ThreadCoreClass coreClass)
{
	const CoreClassMasks& masks = GetCoreClassMasks();
	if (!masks.valid)
		return;
	const cpu_set_t& set = (coreClass == ThreadCoreClass::Performance) ? masks.performance : masks.background;
	sched_setaffinity(0, sizeof(cpu_set_t), &set); // pid 0 = calling thread
}

// ---- THREAD_CORE_MONITOR_BEGIN ----
#include <dirent.h>
#include <unistd.h>
#include <atomic>
#include <thread>
#include <map>
#include <sstream>

namespace
{
	std::thread s_threadCoreMonitor;
	std::atomic<bool> s_threadCoreMonitorStop{false};

	struct ThreadStat
	{
		std::string name;
		uint64 ticks = 0; // utime + stime
		int cpu = -1;     // CPU the thread last ran on
	};

	bool ReadThreadStat(const std::string& taskDir, ThreadStat& out)
	{
		std::ifstream commFile(taskDir + "/comm");
		std::getline(commFile, out.name);
		std::ifstream statFile(taskDir + "/stat");
		std::string line;
		if (!std::getline(statFile, line))
			return false;
		// "pid (comm) state ppid ...": comm may contain spaces/parentheses, so parse after the last ')'
		size_t pos = line.rfind(')');
		if (pos == std::string::npos)
			return false;
		std::istringstream rest(line.substr(pos + 1));
		std::string tok;
		uint64 utime = 0, stime = 0;
		// first token after ')' is field 3 (state). utime = field 14, stime = field 15, processor = field 39
		for (int field = 3; rest >> tok; field++)
		{
			if (field == 14) utime = std::strtoull(tok.c_str(), nullptr, 10);
			else if (field == 15) stime = std::strtoull(tok.c_str(), nullptr, 10);
			else if (field == 39) { out.cpu = std::atoi(tok.c_str()); break; }
		}
		out.ticks = utime + stime;
		return true;
	}

	// returns the value in kB of a "Key:   1234 kB" line from a /proc file, or -1 if not found
	sint64 ReadProcKb(const char* file, const char* key)
	{
		std::ifstream f(file);
		std::string line;
		const size_t keyLen = std::strlen(key);
		while (std::getline(f, line))
		{
			if (line.compare(0, keyLen, key) == 0 && line.size() > keyLen && line[keyLen] == ':')
				return (sint64)std::strtoll(line.c_str() + keyLen + 1, nullptr, 10);
		}
		return -1;
	}

	// parses "some avg10=0.00 ..." / "full avg10=0.00 ..." from /proc/pressure/memory. Returns false if unreadable
	// (Android may block this file for apps)
	bool ReadMemoryPressure(double& someAvg10, double& fullAvg10)
	{
		std::ifstream f("/proc/pressure/memory");
		if (!f)
			return false;
		std::string line;
		bool found = false;
		while (std::getline(f, line))
		{
			size_t pos = line.find("avg10=");
			if (pos == std::string::npos)
				continue;
			double v = std::strtod(line.c_str() + pos + 6, nullptr);
			if (line.compare(0, 4, "some") == 0) { someAvg10 = v; found = true; }
			else if (line.compare(0, 4, "full") == 0) fullAvg10 = v;
		}
		return found;
	}

	void LogMemoryStats()
	{
		const sint64 total = ReadProcKb("/proc/meminfo", "MemTotal");
		const sint64 available = ReadProcKb("/proc/meminfo", "MemAvailable");
		const sint64 swapTotal = ReadProcKb("/proc/meminfo", "SwapTotal");
		const sint64 swapFree = ReadProcKb("/proc/meminfo", "SwapFree");
		const sint64 cached = ReadProcKb("/proc/meminfo", "Cached");
		const sint64 rss = ReadProcKb("/proc/self/status", "VmRSS");
		const sint64 appSwap = ReadProcKb("/proc/self/status", "VmSwap");
		if (total <= 0 || available < 0)
			return;
		std::string pressureStr = "n/a";
		double some = 0.0, full = 0.0;
		if (ReadMemoryPressure(some, full))
			pressureStr = fmt::format("some={:.2f} full={:.2f}", some, full);
		cemuLog_log(LogType::Force, "[CoreMonitor] mem: system available {}MB of {}MB ({}%), cached {}MB, swap used {}MB of {}MB | cemu rss {}MB, cemu swapped {}MB | pressure(avg10) {}",
			available / 1024, total / 1024, available * 100 / total, std::max<sint64>(cached, 0) / 1024,
			std::max<sint64>(swapTotal - swapFree, 0) / 1024, std::max<sint64>(swapTotal, 0) / 1024,
			std::max<sint64>(rss, 0) / 1024, std::max<sint64>(appSwap, 0) / 1024, pressureStr);
	}

	struct MapGroup
	{
		uint64 sizeKb = 0, rssKb = 0, swapKb = 0;
		uint32 count = 0;
	};

	// Logs where the process memory goes: totals by type (anon/file/shmem) and the largest memory mappings grouped by name.
	// Reads /proc/self/smaps, which is comparatively slow, so this is only called every ~30 seconds.
	void LogMemoryBreakdown()
	{
		const sint64 rssAnon = ReadProcKb("/proc/self/status", "RssAnon");
		const sint64 rssFile = ReadProcKb("/proc/self/status", "RssFile");
		const sint64 rssShmem = ReadProcKb("/proc/self/status", "RssShmem");
		const sint64 rss = ReadProcKb("/proc/self/status", "VmRSS");
		const sint64 swap = ReadProcKb("/proc/self/status", "VmSwap");
		const sint64 vmSize = ReadProcKb("/proc/self/status", "VmSize");
		cemuLog_log(LogType::Force, "[CoreMonitor] mem breakdown: rss {}MB = anon {}MB + file {}MB + shmem {}MB | swapped {}MB | virtual size {}MB",
			std::max<sint64>(rss, 0) / 1024, std::max<sint64>(rssAnon, 0) / 1024, std::max<sint64>(rssFile, 0) / 1024,
			std::max<sint64>(rssShmem, 0) / 1024, std::max<sint64>(swap, 0) / 1024, std::max<sint64>(vmSize, 0) / 1024);

		std::ifstream f("/proc/self/smaps");
		if (!f)
			return;
		struct Mapping { std::string name; uint64 sizeKb = 0, rssKb = 0, swapKb = 0; };
		std::map<std::string, MapGroup> groups;
		std::vector<Mapping> mappings;
		Mapping cur;
		bool haveCur = false;
		auto flush = [&]()
		{
			if (!haveCur)
				return;
			MapGroup& g = groups[cur.name];
			g.sizeKb += cur.sizeKb; g.rssKb += cur.rssKb; g.swapKb += cur.swapKb; g.count++;
			if (cur.rssKb + cur.swapKb >= 64 * 1024) // only remember big individual mappings (>= 64MB resident+swapped)
				mappings.push_back(cur);
		};
		std::string line;
		while (std::getline(f, line))
		{
			// a mapping header looks like "7f1234000-7f1238000 rw-p 00000000 00:00 0   /path/name"; field lines look like "Rss:   12 kB"
			const size_t dash = line.find('-');
			const size_t space = line.find(' ');
			bool isHeader = dash != std::string::npos && space != std::string::npos && dash < space;
			for (size_t i = 0; isHeader && i < dash; i++)
				isHeader = std::isxdigit((unsigned char)line[i]) != 0;
			if (isHeader)
			{
				flush();
				cur = Mapping();
				haveCur = true;
				std::istringstream hdr(line);
				std::string range, perms, offset, dev, inode, path;
				hdr >> range >> perms >> offset >> dev >> inode;
				std::getline(hdr, path);
				const size_t first = path.find_first_not_of(' ');
				path = first == std::string::npos ? std::string() : path.substr(first);
				if (path.empty())
					path = "[anon]";
				else if (path[0] == '/' && path.rfind("/dev/", 0) != 0) // keep device names, shorten file paths to the file name
					path = path.substr(path.find_last_of('/') + 1);
				cur.name = path;
			}
			else if (haveCur)
			{
				if (line.compare(0, 5, "Size:") == 0) cur.sizeKb = std::strtoull(line.c_str() + 5, nullptr, 10);
				else if (line.compare(0, 4, "Rss:") == 0) cur.rssKb = std::strtoull(line.c_str() + 4, nullptr, 10);
				else if (line.compare(0, 5, "Swap:") == 0) cur.swapKb = std::strtoull(line.c_str() + 5, nullptr, 10);
			}
		}
		flush();

		std::vector<std::pair<std::string, MapGroup>> sorted(groups.begin(), groups.end());
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.rssKb + a.second.swapKb > b.second.rssKb + b.second.swapKb; });
		for (size_t i = 0; i < sorted.size() && i < 6; i++)
		{
			const MapGroup& g = sorted[i].second;
			if (g.rssKb + g.swapKb < 16 * 1024)
				break;
			cemuLog_log(LogType::Force, "[CoreMonitor]   mem group {:<32} rss {:>5}MB swap {:>5}MB ({} mappings, {}MB virtual)", sorted[i].first.substr(0, 32), g.rssKb / 1024, g.swapKb / 1024, g.count, g.sizeKb / 1024);
		}
		std::sort(mappings.begin(), mappings.end(), [](const Mapping& a, const Mapping& b) { return a.rssKb + a.swapKb > b.rssKb + b.swapKb; });
		for (size_t i = 0; i < mappings.size() && i < 4; i++)
			cemuLog_log(LogType::Force, "[CoreMonitor]   big mapping {:<26} size {:>5}MB rss {:>5}MB swap {:>5}MB", mappings[i].name.substr(0, 26), mappings[i].sizeKb / 1024, mappings[i].rssKb / 1024, mappings[i].swapKb / 1024);
	}

	void ThreadCoreMonitorFunc(uint32 intervalSeconds)
	{
		SetThreadName("CoreMonitor");
		const long ticksPerSecond = sysconf(_SC_CLK_TCK);
		const CoreClassMasks& masks = GetCoreClassMasks();
		if (masks.valid)
		{
			std::string big, little;
			for (int i = 0; i < CPU_SETSIZE; i++)
			{
				if (CPU_ISSET(i, &masks.performance)) big += fmt::format("{} ", i);
				else if (CPU_ISSET(i, &masks.background)) little += fmt::format("{} ", i);
			}
			cemuLog_log(LogType::Force, "[CoreMonitor] big cores: {}| little cores: {}", big, little);
		}
		else
			cemuLog_log(LogType::Force, "[CoreMonitor] CPU has symmetric cores or topology is unknown");

		std::map<int, uint64> previousTicks; // tid -> ticks
		uint32 reportCount = 0;
		const uint32 breakdownEvery = std::max<uint32>(1, 30 / intervalSeconds); // memory breakdown roughly every 30 seconds
		while (!s_threadCoreMonitorStop)
		{
			for (uint32 i = 0; i < intervalSeconds * 10 && !s_threadCoreMonitorStop; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			if (s_threadCoreMonitorStop)
				break;

			struct Entry { std::string name; int tid; int cpu; double usage; };
			std::vector<Entry> entries;
			double total = 0.0;
			if (DIR* dir = opendir("/proc/self/task"))
			{
				while (dirent* ent = readdir(dir))
				{
					int tid = std::atoi(ent->d_name);
					if (tid <= 0)
						continue;
					ThreadStat st;
					if (!ReadThreadStat(fmt::format("/proc/self/task/{}", tid), st))
						continue;
					uint64 prev = previousTicks.count(tid) ? previousTicks[tid] : st.ticks;
					double usage = (double)(st.ticks - prev) * 100.0 / ((double)ticksPerSecond * intervalSeconds);
					previousTicks[tid] = st.ticks;
					total += usage;
					entries.push_back({st.name, tid, st.cpu, usage});
				}
				closedir(dir);
			}
			std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.usage > b.usage; });
			LogMemoryStats();
			if (reportCount++ % breakdownEvery == 0)
				LogMemoryBreakdown();
			const int numCores = (int)sysconf(_SC_NPROCESSORS_CONF);
			cemuLog_log(LogType::Force, "[CoreMonitor] process total {:.0f}% of one core ({:.0f}% of {} cores)", total, total / std::max(numCores, 1), numCores);
			for (const Entry& e : entries)
			{
				if (e.usage < 1.0)
					continue;
				const char* cls = !masks.valid ? "" : (CPU_ISSET(e.cpu, &masks.performance) ? "(big)" : "(little)");
				cemuLog_log(LogType::Force, "[CoreMonitor]   {:<16} tid={:<6} cpu={}{} {:.0f}%", e.name, e.tid, e.cpu, cls, e.usage);
			}
		}
	}
}

void StartThreadCoreMonitor(uint32 intervalSeconds)
{
	if (s_threadCoreMonitor.joinable())
		return;
	s_threadCoreMonitorStop = false;
	s_threadCoreMonitor = std::thread(ThreadCoreMonitorFunc, std::max<uint32>(intervalSeconds, 1));
}

void StopThreadCoreMonitor()
{
	s_threadCoreMonitorStop = true;
	if (s_threadCoreMonitor.joinable())
		s_threadCoreMonitor.join();
}
// ---- THREAD_CORE_MONITOR_END ----
#else
void SetThreadCoreClass(ThreadCoreClass) {}
void StartThreadCoreMonitor(uint32) {}
void StopThreadCoreMonitor() {}
#endif

#if BOOST_OS_WINDOWS
std::pair<DWORD, DWORD> GetWindowsVersion()
{
	using RtlGetVersion_t = LONG(*)(POSVERSIONINFOEXW);
	static RtlGetVersion_t pRtlGetVersion = nullptr;
	if(!pRtlGetVersion) 
		pRtlGetVersion = (RtlGetVersion_t)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
	cemu_assert(pRtlGetVersion);

	OSVERSIONINFOEXW version_info{};
	pRtlGetVersion(&version_info);
	return { version_info.dwMajorVersion, version_info.dwMinorVersion };
}

bool IsWindows81OrGreater()
{
	const auto [major, minor] = GetWindowsVersion();
	return major > 6 || (major == 6 && minor >= 3);
}

bool IsWindows10OrGreater()
{
	const auto [major, minor] = GetWindowsVersion();
	return major >= 10;
}
#endif

fs::path GetParentProcess()
{
	fs::path result;
	
#if BOOST_OS_WINDOWS
	HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if(hSnapshot != INVALID_HANDLE_VALUE)
	{
		DWORD pid = GetCurrentProcessId();
		
		PROCESSENTRY32 pe{};
		pe.dwSize = sizeof(pe);
		for(BOOL ret = Process32First(hSnapshot, &pe); ret; ret = Process32Next(hSnapshot, &pe))
		{
			if(pe.th32ProcessID == pid)
			{
				HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ParentProcessID);
				if(hProcess)
				{
					wchar_t tmp[MAX_PATH];
					DWORD size = std::size(tmp);
					if (QueryFullProcessImageNameW(hProcess, 0, tmp, &size) && size > 0)
						result = tmp;
					
					CloseHandle(hProcess);
				}
				break;
			}
		}
		
		CloseHandle(hSnapshot);
	}
#else
	assert_dbg();
#endif

	return result;
}

std::string ltrim_copy(const std::string& s)
{
	std::string result = s;
	ltrim(result);
	return result;
}

std::string rtrim_copy(const std::string& s)
{
	std::string result = s;
	rtrim(result);
	return result;
}

uint32_t GetPhysicalCoreCount()
{
	static uint32_t s_core_count = 0;
	if (s_core_count != 0)
		return s_core_count;
	
#if BOOST_OS_WINDOWS
	auto core_count = std::thread::hardware_concurrency();

	// Get physical cores
	PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer = nullptr;
	DWORD returnLength = 0;
	GetLogicalProcessorInformation(buffer, &returnLength);
	if (returnLength > 0)
	{
		buffer = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION)malloc(returnLength);
		if (GetLogicalProcessorInformation(buffer, &returnLength))
		{
			uint32_t counter = 0;
			for (DWORD i = 0; i < returnLength / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION); ++i)
			{
				if (buffer[i].Relationship == RelationProcessorCore)
					++counter;
			}

			if (counter > 0 && counter < core_count)
				core_count = counter;
		}

		free(buffer);
	}

	s_core_count = core_count;
	return core_count;
#else
	return std::thread::hardware_concurrency();
#endif
}

bool TestWriteAccess(const fs::path& p)
{
	std::error_code ec;
	// must be path and must exist
	if (!fs::exists(p, ec) || !fs::is_directory(p, ec))
		return false;

	// retry 3 times
	for (int i = 0; i < 3; ++i)
	{
		const auto filename = p / fmt::format("_{}.tmp", GenerateRandomString(8));
		if (fs::exists(filename, ec))
			continue;

		std::ofstream file(filename);
		if (!file.is_open()) // file couldn't be created
			break;
		
		file.close();

		fs::remove(filename, ec);
		return true;
	}
	
	return false;
}

// make path relative to Cemu directory
fs::path MakeRelativePath(const fs::path& base, const fs::path& path)
{
	try
	{
		return fs::relative(path, base);
	}
	catch (const std::exception&)
	{
		return path;
	}
}

#ifdef HAS_DIRECTINPUT
bool GUIDFromString(const char* string, GUID& guid)
{
	unsigned long p0;
	int p1, p2, p3, p4, p5, p6, p7, p8, p9, p10;
	const sint32 count = sscanf_s(string, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7, &p8, &p9, &p10);
	if (count != 11)
		return false;

	guid.Data1 = p0;
	guid.Data2 = p1;
	guid.Data3 = p2;
	guid.Data4[0] = p3;
	guid.Data4[1] = p4;
	guid.Data4[2] = p5;
	guid.Data4[3] = p6;
	guid.Data4[4] = p7;
	guid.Data4[5] = p8;
	guid.Data4[6] = p9;
	guid.Data4[7] = p10;
	return count == 11;
}

std::string StringFromGUID(const GUID& guid)
{
	char temp[256];
	sprintf(temp, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
		guid.Data1, guid.Data2, guid.Data3,
		guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
	return std::string(temp);
}

std::wstring WStringFromGUID(const GUID& guid)
{
	wchar_t temp[256];
	swprintf_s(temp, L"%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
		guid.Data1, guid.Data2, guid.Data3,
		guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);

	return std::wstring(temp);
}
#endif

std::vector<std::string_view> TokenizeView(std::string_view str, char delimiter)
{
	std::vector<std::string_view> result;

	size_t last_token_index = 0;
	for (auto index = str.find(delimiter); index != std::string_view::npos; index = str.find(delimiter, index + 1))
	{
		const auto token = str.substr(last_token_index, index - last_token_index);
		result.emplace_back(token);

		last_token_index = index + 1;
	}

	try
	{
		const auto token = str.substr(last_token_index);
		result.emplace_back(token);
	}
	catch (const std::invalid_argument&) {}

	return result;
}

std::vector<std::string> Tokenize(std::string_view str, char delimiter)
{
	std::vector<std::string> result;

	size_t last_token_index = 0;
	for (auto index = str.find(delimiter); index != std::string_view::npos; index = str.find(delimiter, index + 1))
	{
		const auto token = str.substr(last_token_index, index - last_token_index);
		result.emplace_back(token);

		last_token_index = index + 1;
	}

	try
	{
		const auto token = str.substr(last_token_index);
		result.emplace_back(token);
	}
	catch (const std::invalid_argument&) {}

	return result;
}

std::string GenerateRandomString(size_t length)
{
	const std::string kCharacters{
	"abcdefghijklmnopqrstuvwxyz"
	"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
	"1234567890" };
	return GenerateRandomString(length, kCharacters);
}

std::string GenerateRandomString(const size_t length, const std::string_view characters)
{
	assert(!characters.empty());
	std::string result;
	result.resize(length);

	std::random_device rd;
	std::mt19937 gen(rd());
     
        // workaround for static asserts using boost
        boost::random::uniform_int_distribution<decltype(characters.size())> index_dist(0, characters.size() - 1);
	std::generate_n(
		result.begin(),
		length,
		[&] { return characters[index_dist(gen)]; }
	);

	return result;
}

std::optional<std::vector<uint8>> zlibDecompress(const std::vector<uint8>& compressed, size_t sizeHint)
{
	int err;
	std::vector<uint8> decompressed;
	size_t outWritten = 0;
	size_t bytesPerIteration = sizeHint;
	z_stream stream;
	stream.zalloc = Z_NULL;
	stream.zfree = Z_NULL;
	stream.opaque = Z_NULL;
	stream.avail_in = compressed.size();
	stream.next_in = (Bytef*)compressed.data();
	err = inflateInit2(&stream, 32); // 32 is a zlib magic value to enable header detection
	if (err != Z_OK)
		return {};

	do
	{
		decompressed.resize(decompressed.size() + bytesPerIteration);
		const auto availBefore = decompressed.size() - outWritten;
		stream.avail_out = availBefore;
		stream.next_out = decompressed.data() + outWritten;
		err = inflate(&stream, Z_NO_FLUSH);
		if (!(err == Z_OK || err == Z_STREAM_END))
		{
			inflateEnd(&stream);
			return {};
		}
		outWritten += availBefore - stream.avail_out;
		bytesPerIteration *= 2;
	}
	while (err != Z_STREAM_END);

	inflateEnd(&stream);
	decompressed.resize(stream.total_out);

	return decompressed;
}
