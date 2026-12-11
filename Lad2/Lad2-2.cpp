/*
 * Lad2-2.cpp - ตรวจสอบสถานะ Process ในระบบ และแสดงผลเป็นตาราง
 *
 * รองรับ:
 *   - Linux / GitHub Codespaces : อ่านข้อมูลจาก /proc
 *   - Windows                   : ใช้ CreateToolhelp32Snapshot (tlhelp32)
 *
 * การใช้งาน:
 *   ./Lad2-2              แสดง process ทั้งหมดเป็นตาราง
 *   ./Lad2-2 <pid>        แสดงรายละเอียดของ process ตาม PID
 *   ./Lad2-2 -p <pid>     เหมือนด้านบน
 *   ./Lad2-2 -h           แสดงวิธีใช้งาน
 *
 * คอมไพล์บน Linux / GitHub Codespaces:
 *   g++ -std=c++17 -Wall -Wextra -O2 Lad2-2.cpp -o Lad2-2
 */

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {

constexpr int kPidWidth = 7;
constexpr int kPpidWidth = 7;
constexpr int kUserWidth = 10;
constexpr int kStateWidth = 3;
constexpr int kThreadWidth = 4;
constexpr int kRssWidth = 10;
constexpr int kMemWidth = 6;
constexpr int kCommandWidth = 40;
constexpr int kTableWidth = kPidWidth + kPpidWidth + kUserWidth + kStateWidth +
                            kThreadWidth + kRssWidth + kMemWidth +
                            kCommandWidth + 7;

struct ProcInfo {
    int pid = 0;
    int ppid = 0;
    unsigned uid = 0;
    std::string user = "-";
    std::string name = "?";
    std::string cmd;
    char state = '?';
    std::string stateDesc;
    unsigned long vszKb = 0;
    unsigned long rssKb = 0;
    int threads = 0;
};

#if defined(_WIN32)
std::string trim(const std::string& s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(begin, end - begin);
}
#endif

/* ตัดข้อความให้พอดีกับความกว้างของคอลัมน์ */
std::string fit(const std::string& s, std::size_t width) {
    if (s.size() <= width) return s;
    if (width < 4) return s.substr(0, width);
    return s.substr(0, width - 3) + "...";
}

/* แปลงรหัสสถานะ process ให้เป็นข้อความอ่านง่าย */
const char* stateText(char code) {
    switch (code) {
        case 'R': return "Running";
        case 'S': return "Sleeping (interruptible)";
        case 'D': return "Disk sleep (uninterruptible)";
        case 'T': return "Stopped";
        case 't': return "Tracing stop";
        case 'Z': return "Zombie";
        case 'X': return "Dead";
        case 'I': return "Idle";
        default:  return "Unknown";
    }
}

bool isNumber(const std::string& s) {
    return !s.empty() &&
           std::all_of(s.begin(), s.end(),
                       [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool parsePid(const std::string& s, int& out) {
    if (!isNumber(s)) return false;

    errno = 0;
    char* end = nullptr;
    long value = std::strtol(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0' ||
        value <= 0 || value > 4194304) {
        return false;
    }

    out = static_cast<int>(value);
    return true;
}

#if !defined(_WIN32)

/* อ่าน RAM ทั้งหมดจาก /proc/meminfo (หน่วย kB) */
unsigned long memTotalKb() {
    std::ifstream in("/proc/meminfo");
    std::string line;
    unsigned long kb = 0;

    while (std::getline(in, line)) {
        if (std::sscanf(line.c_str(), "MemTotal: %lu kB", &kb) == 1) break;
    }
    return kb;
}

/* อ่าน command line เต็มจาก /proc/<pid>/cmdline */
std::string readCmdline(int pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/cmdline",
                     std::ios::binary);
    if (!in) return "";

    std::string raw((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    std::string out;
    out.reserve(raw.size());

    for (unsigned char c : raw) {
        if (c == '\0') {
            out.push_back(' ');
        } else if (std::isprint(c) || c == '\t') {
            out.push_back(static_cast<char>(c));
        }
    }

    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

/* อ่านข้อมูลของ process จาก /proc/<pid>/status และ cmdline */
bool readProc(int pid, ProcInfo& info) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/status");
    if (!in) return false;

    info = ProcInfo{};
    info.pid = pid;
    info.state = '?';
    info.user = "-";

    std::string line;
    unsigned uid = 0;
    bool hasUid = false;

    while (std::getline(in, line)) {
        if (line.rfind("Name:", 0) == 0) {
            std::istringstream ss(line.substr(5));
            ss >> info.name;
        } else if (line.rfind("State:", 0) == 0) {
            std::size_t p = line.find_first_not_of(" \t", 6);
            if (p != std::string::npos) info.state = line[p];

            std::size_t l = line.find('(', p == std::string::npos ? 0 : p);
            std::size_t r = line.find(')', p == std::string::npos ? 0 : p);
            if (l != std::string::npos && r != std::string::npos && r > l + 1) {
                info.stateDesc = line.substr(l + 1, r - l - 1);
            }
        } else if (line.rfind("PPid:", 0) == 0) {
            std::istringstream ss(line.substr(5));
            ss >> info.ppid;
        } else if (line.rfind("Uid:", 0) == 0) {
            std::istringstream ss(line.substr(4));
            ss >> uid;
            hasUid = true;
        } else if (line.rfind("VmSize:", 0) == 0) {
            std::istringstream ss(line.substr(7));
            ss >> info.vszKb;
        } else if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream ss(line.substr(6));
            ss >> info.rssKb;
        } else if (line.rfind("Threads:", 0) == 0) {
            std::istringstream ss(line.substr(8));
            ss >> info.threads;
        }
    }

    info.uid = uid;
    if (hasUid) {
        struct passwd pwd;
        struct passwd* result = nullptr;
        char buf[1024];

        if (getpwuid_r(static_cast<uid_t>(uid), &pwd, buf, sizeof(buf),
                       &result) == 0 &&
            result != nullptr) {
            info.user = result->pw_name;
        } else {
            info.user = std::to_string(uid);
        }
    }

    info.cmd = readCmdline(pid);
    if (info.cmd.empty()) info.cmd = "[" + info.name + "]";

    return true;
}

/* รวม process ทั้งหมดจาก /proc */
std::vector<ProcInfo> collectProcesses() {
    std::vector<ProcInfo> list;
    DIR* dir = opendir("/proc");
    if (dir == nullptr) {
        std::cerr << "ไม่สามารถเปิด /proc: " << std::strerror(errno) << '\n';
        return list;
    }

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string id = ent->d_name;
        if (!isNumber(id)) continue;

        ProcInfo info;
        if (readProc(std::atoi(id.c_str()), info)) {
            list.push_back(std::move(info));
        }
    }
    closedir(dir);

    std::sort(list.begin(), list.end(),
              [](const ProcInfo& a, const ProcInfo& b) {
                  return a.pid < b.pid;
              });
    return list;
}

#else /* _WIN32 */

unsigned long memTotalKb() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        return static_cast<unsigned long>(status.ullTotalPhys / 1024ULL);
    }
    return 0;
}

/* รวม process ทั้งหมดด้วย Windows API */
std::vector<ProcInfo> collectProcesses() {
    std::vector<ProcInfo> list;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        std::cerr << "CreateToolhelp32Snapshot ล้มเหลว: " << GetLastError() << '\n';
        return list;
    }

    PROCESSENTRY32A entry{};
    entry.dwSize = sizeof(entry);

    if (Process32FirstA(snapshot, &entry)) {
        do {
            ProcInfo info;
            info.pid = static_cast<int>(entry.th32ProcessID);
            info.ppid = static_cast<int>(entry.th32ParentProcessID);
            info.name = trim(entry.szExeFile);
            info.cmd = info.name;
            info.state = 'R';
            info.threads = static_cast<int>(entry.cntThreads);
            list.push_back(std::move(info));
        } while (Process32NextA(snapshot, &entry));
    }

    CloseHandle(snapshot);

    std::sort(list.begin(), list.end(),
              [](const ProcInfo& a, const ProcInfo& b) {
                  return a.pid < b.pid;
              });
    return list;
}

bool readProc(int pid, ProcInfo& info) {
    std::vector<ProcInfo> all = collectProcesses();
    auto it = std::find_if(all.begin(), all.end(),
                           [pid](const ProcInfo& p) { return p.pid == pid; });
    if (it == all.end()) return false;
    info = *it;
    return true;
}

#endif /* _WIN32 */

void printSeparator(char ch = '-') {
    std::cout << std::string(kTableWidth, ch) << '\n';
}

/* พิมพ์แถวแบบ key/value ของหน้ารายละเอียด */
void printKv(const std::string& key, const std::string& value) {
    std::cout << "| " << std::left << std::setw(18) << key
              << " | " << std::setw(58) << fit(value, 58) << " |\n";
}

void printDetailHeader() {
    std::cout << "+--------------------+"
                 "------------------------------------------------------------+\n";
}

/* แสดงรายละเอียดของ process ตาม PID */
bool showProcessStatus(int pid) {
    ProcInfo info;
    if (!readProc(pid, info)) {
        std::cerr << "ไม่พบ process PID " << pid
                  << " (อาจจบไปแล้ว หรือไม่มีสิทธิ์อ่าน)\n";
        return false;
    }

    const unsigned long totalKb = memTotalKb();
    const double memPct = totalKb > 0
                              ? static_cast<double>(info.rssKb) * 100.0 /
                                    static_cast<double>(totalKb)
                              : 0.0;

    std::cout << "=== Process Status (PID " << pid << ") ===\n\n";
    printDetailHeader();
    std::cout << "| " << std::left << std::setw(18) << "Field"
              << " | " << std::setw(58) << "Value" << " |\n";
    printDetailHeader();

    printKv("PID", std::to_string(info.pid));
    printKv("Name", info.name);
    printKv("Command", info.cmd);

    std::ostringstream state;
    state << info.state << " (" << stateText(info.state) << ")";
    if (!info.stateDesc.empty()) state << " [" << info.stateDesc << "]";
    printKv("State", state.str());

    printKv("PPID", std::to_string(info.ppid));

    std::ostringstream uid;
    uid << info.uid << " (" << (info.user.empty() ? "-" : info.user) << ")";
    printKv("UID / User", uid.str());

    printKv("Threads", std::to_string(info.threads));

    std::ostringstream vmSize;
    vmSize << info.vszKb << " kB (" << std::fixed << std::setprecision(1)
           << static_cast<double>(info.vszKb) / 1024.0 << " MB)";
    printKv("VmSize", vmSize.str());

    std::ostringstream vmRss;
    vmRss << info.rssKb << " kB (" << std::fixed << std::setprecision(1)
          << static_cast<double>(info.rssKb) / 1024.0 << " MB)";
    printKv("VmRSS", vmRss.str());

    std::ostringstream mem;
    mem << std::fixed << std::setprecision(2) << memPct << " %";
    printKv("%MEM", mem.str());

    printDetailHeader();
    return true;
}

/* แสดง process ทั้งหมดเป็นตาราง พร้อมสรุปจำนวนตามสถานะ */
void listAllProcesses() {
    std::vector<ProcInfo> list = collectProcesses();
    const unsigned long totalKb = memTotalKb();

    int nRunning = 0;
    int nSleep = 0;
    int nDisk = 0;
    int nStopped = 0;
    int nZombie = 0;
    int nOther = 0;
    unsigned long rssSum = 0;

    std::cout << "=== รายการ Process ในระบบ (" << list.size()
              << " process) ===\n\n";

    std::cout << std::left
              << std::setw(kPidWidth) << "PID"
              << std::setw(kPpidWidth) << "PPID"
              << std::setw(kUserWidth) << "USER"
              << std::setw(kStateWidth) << "ST"
              << std::setw(kThreadWidth) << "THR"
              << std::setw(kRssWidth) << "RSS(KB)"
              << std::setw(kMemWidth) << "%MEM"
              << "COMMAND\n";
    printSeparator();

    for (const ProcInfo& p : list) {
        const double memPct = totalKb > 0
                                  ? static_cast<double>(p.rssKb) * 100.0 /
                                        static_cast<double>(totalKb)
                                  : 0.0;

        rssSum += p.rssKb;
        switch (p.state) {
            case 'R': nRunning++; break;
            case 'S': nSleep++;   break;
            case 'D': nDisk++;    break;
            case 'T':
            case 't': nStopped++; break;
            case 'Z': nZombie++;  break;
            default:  nOther++;   break;
        }

        std::ostringstream mem;
        mem << std::fixed << std::setprecision(1) << memPct << '%';

        std::cout << std::left
                  << std::setw(kPidWidth) << p.pid
                  << std::setw(kPpidWidth) << p.ppid
                  << std::setw(kUserWidth) << fit(p.user, kUserWidth)
                  << std::setw(kStateWidth) << p.state
                  << std::setw(kThreadWidth) << p.threads
                  << std::setw(kRssWidth) << p.rssKb
                  << std::setw(kMemWidth) << mem.str()
                  << fit(p.cmd, kCommandWidth) << '\n';
    }

    printSeparator();
    std::cout << "รวม " << list.size() << " process | RSS รวม "
              << std::fixed << std::setprecision(1)
              << static_cast<double>(rssSum) / 1024.0 << " MB\n";
    std::cout << "สถานะ: Running=" << nRunning
              << "  Sleeping=" << nSleep
              << "  Disk sleep=" << nDisk
              << "  Stopped=" << nStopped
              << "  Zombie=" << nZombie
              << "  อื่น ๆ=" << nOther << '\n';
    std::cout << "ST: R=Running  S=Sleeping  D=Disk sleep  T=Stopped  t=Tracing\n";
    std::cout << "    Z=Zombie   X=Dead      I=Idle\n";
}

void printUsage(const char* prog) {
    std::cout << "Usage:\n"
              << "  " << prog << "              แสดง process ทั้งหมดเป็นตาราง\n"
              << "  " << prog << " <pid>        แสดงรายละเอียดของ process ตาม PID\n"
              << "  " << prog << " -p <pid>     เหมือนด้านบน\n"
              << "  " << prog << " -h|--help    แสดงวิธีใช้งาน\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    const char* pidArg = nullptr;

    if (argc >= 2 &&
        (std::strcmp(argv[1], "-h") == 0 ||
         std::strcmp(argv[1], "--help") == 0)) {
        printUsage(argv[0]);
        return 0;
    }

    if (argc == 3 && std::strcmp(argv[1], "-p") == 0) {
        pidArg = argv[2];
    } else if (argc == 2) {
        pidArg = argv[1];
    } else if (argc != 1) {
        printUsage(argv[0]);
        return 1;
    }

    if (pidArg == nullptr) {
        listAllProcesses();
        return 0;
    }

    int pid = 0;
    if (!parsePid(pidArg, pid)) {
        std::cerr << "PID ไม่ถูกต้อง: " << pidArg << '\n';
        printUsage(argv[0]);
        return 1;
    }

    return showProcessStatus(pid) ? 0 : 1;
}
