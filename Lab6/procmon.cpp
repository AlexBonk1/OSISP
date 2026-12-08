#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

struct ProcessInfo {
    DWORD pid = 0;
    DWORD parent_pid = 0;
    DWORD threads = 0;
    std::string exe_name;
    bool access_ok = false;
    DWORD access_error = 0;
    SIZE_T working_set_bytes = 0;
    SIZE_T peak_working_set_bytes = 0;
    SIZE_T private_bytes = 0;
    double user_time_ms = 0.0;
    double kernel_time_ms = 0.0;
    double uptime_sec = 0.0;
};

struct SystemSummary {
    std::string computer_name;
    std::string arch;
    DWORD logical_processors = 0;
    DWORDLONG total_phys_mb = 0;
    DWORDLONG avail_phys_mb = 0;
    DWORD memory_load_pct = 0;
    ULONGLONG uptime_sec = 0;
};

struct Config {
    std::string mode = "list"; // list | watch | test-protected
    DWORD watch_pid = 0;
    DWORD interval_ms = 250;
    int samples = 12;
    std::string filter = "";
    bool accessible_only = false;
    std::string csv_path = "";
    std::string log_path = "";
    std::string config_name = "";
    int run_id = 1;
    bool verbose = false;
};

static std::ofstream g_log_file;
static bool g_verbose = false;

static std::string current_timestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return std::string(buf);
}

static std::string win32_error_text(DWORD err) {
    char* msg_buf = nullptr;
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&msg_buf),
        0,
        nullptr);
    std::string res;
    if (len > 0 && msg_buf != nullptr) {
        res.assign(msg_buf, len);
        while (!res.empty() && (res.back() == '\r' || res.back() == '\n')) res.pop_back();
        LocalFree(msg_buf);
    } else {
        res = "Unknown Win32 error";
    }
    return res;
}

static void log_event(const std::string& line) {
    std::string full = "[" + current_timestamp() + "] " + line;
    if (g_verbose) {
        std::cout << full << "\n";
    }
    if (g_log_file.is_open()) {
        g_log_file << full << "\n";
        g_log_file.flush();
    }
}

static double filetime_to_ms(const FILETIME& ft) {
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return static_cast<double>(ui.QuadPart) / 10000.0; // 100ns -> ms
}

static double qpc_diff_ms(const LARGE_INTEGER& t0, const LARGE_INTEGER& t1, const LARGE_INTEGER& freq) {
    return static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

static SystemSummary query_system_summary() {
    SystemSummary s;
    char comp_buf[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD comp_len = sizeof(comp_buf);
    if (GetComputerNameExA(ComputerNameDnsHostname, comp_buf, &comp_len)) {
        s.computer_name = comp_buf;
    } else {
        s.computer_name = "UNKNOWN";
    }

    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    s.logical_processors = si.dwNumberOfProcessors;
    switch (si.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: s.arch = "x64 (AMD64)"; break;
        case PROCESSOR_ARCHITECTURE_ARM64: s.arch = "ARM64"; break;
        case PROCESSOR_ARCHITECTURE_INTEL: s.arch = "x86"; break;
        default: s.arch = "Other"; break;
    }

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        s.total_phys_mb = ms.ullTotalPhys / (1024 * 1024);
        s.avail_phys_mb = ms.ullAvailPhys / (1024 * 1024);
        s.memory_load_pct = ms.dwMemoryLoad;
    }

    s.uptime_sec = GetTickCount64() / 1000ULL;
    return s;
}

static bool query_single_process_metrics(DWORD pid, ProcessInfo& info) {
    info.access_ok = false;
    info.access_error = 0;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (hProc == nullptr) {
        DWORD err = GetLastError();
        // Fallback: try query-only if VM_READ is denied
        hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc == nullptr) {
            info.access_error = err;
            return false;
        }
    }

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(hProc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        info.working_set_bytes = pmc.WorkingSetSize;
        info.peak_working_set_bytes = pmc.PeakWorkingSetSize;
        info.private_bytes = pmc.PrivateUsage;
        info.access_ok = true;
    } else {
        info.access_error = GetLastError();
    }

    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
    if (GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
        info.kernel_time_ms = filetime_to_ms(ftKernel);
        info.user_time_ms = filetime_to_ms(ftUser);

        FILETIME ftNow{};
        GetSystemTimeAsFileTime(&ftNow);
        double now_ms = filetime_to_ms(ftNow);
        double create_ms = filetime_to_ms(ftCreate);
        if (now_ms >= create_ms) {
            info.uptime_sec = (now_ms - create_ms) / 1000.0;
        }
    }

    CloseHandle(hProc);
    return info.access_ok;
}

static bool enumerate_processes(std::vector<ProcessInfo>& out, double& enum_ms,
                                int& accessible_cnt, int& denied_cnt, const std::string& filter) {
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        log_event("SNAPSHOT_CREATE status=ERROR func=CreateToolhelp32Snapshot err=" +
                  std::to_string(err) + " desc=\"" + win32_error_text(err) + "\"");
        return false;
    }

    PROCESSENTRY32 pe{};
    pe.dwSize = sizeof(pe);
    accessible_cnt = 0;
    denied_cnt = 0;

    if (!Process32First(hSnap, &pe)) {
        DWORD err = GetLastError();
        log_event("PROCESS_FIRST status=ERROR func=Process32First err=" +
                  std::to_string(err) + " desc=\"" + win32_error_text(err) + "\"");
        CloseHandle(hSnap);
        return false;
    }

    std::string filter_lower = filter;
    std::transform(filter_lower.begin(), filter_lower.end(), filter_lower.begin(), ::tolower);

    do {
        std::string name = pe.szExeFile;
        if (!filter_lower.empty()) {
            std::string name_lower = name;
            std::transform(name_lower.begin(), name_lower.end(), name_lower.begin(), ::tolower);
            if (name_lower.find(filter_lower) == std::string::npos) {
                continue;
            }
        }

        ProcessInfo pi;
        pi.pid = pe.th32ProcessID;
        pi.parent_pid = pe.th32ParentProcessID;
        pi.threads = pe.cntThreads;
        pi.exe_name = name;

        if (query_single_process_metrics(pi.pid, pi)) {
            ++accessible_cnt;
        } else {
            ++denied_cnt;
        }
        out.push_back(pi);
    } while (Process32Next(hSnap, &pe));

    CloseHandle(hSnap);
    QueryPerformanceCounter(&t1);
    enum_ms = qpc_diff_ms(t0, t1, freq);

    log_event("SNAPSHOT_ENUM status=OK total=" + std::to_string(out.size()) +
              " accessible=" + std::to_string(accessible_cnt) +
              " denied=" + std::to_string(denied_cnt) +
              " timeMs=" + std::to_string(enum_ms));
    return true;
}

static bool find_process_in_snapshot(DWORD target_pid, DWORD& threads, std::string& exe_name) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32 pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32First(hSnap, &pe)) {
        do {
            if (pe.th32ProcessID == target_pid) {
                threads = pe.cntThreads;
                exe_name = pe.szExeFile;
                found = true;
                break;
            }
        } while (Process32Next(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return found;
}

static int run_list_mode(const Config& cfg) {
    SystemSummary sys = query_system_summary();
    std::cout << "=== System Information ===\n"
              << "Computer: " << sys.computer_name
              << " | Arch: " << sys.arch
              << " | Logical CPUs: " << sys.logical_processors
              << " | RAM: " << (sys.total_phys_mb - sys.avail_phys_mb) << "/" << sys.total_phys_mb
              << " MB (" << sys.memory_load_pct << "% used)"
              << " | Uptime: " << sys.uptime_sec << " s\n\n";

    std::vector<ProcessInfo> procs;
    double enum_ms = 0.0;
    int accessible = 0, denied = 0;
    if (!enumerate_processes(procs, enum_ms, accessible, denied, cfg.filter)) {
        return 1;
    }

    std::sort(procs.begin(), procs.end(), [](const ProcessInfo& a, const ProcessInfo& b) {
        return a.working_set_bytes > b.working_set_bytes;
    });

    std::cout << std::left << std::setw(8) << "PID"
              << std::setw(28) << "Executable"
              << std::right << std::setw(10) << "Threads"
              << std::setw(13) << "WS (MB)"
              << std::setw(13) << "Priv (MB)"
              << std::setw(13) << "CPU (ms)"
              << std::setw(14) << "Status" << "\n";
    std::cout << std::string(99, '-') << "\n";

    int shown = 0;
    for (const auto& p : procs) {
        if (cfg.accessible_only && !p.access_ok) continue;
        if (shown < 25 || !cfg.filter.empty()) {
            std::cout << std::left << std::setw(8) << p.pid
                      << std::setw(28) << p.exe_name.substr(0, 27)
                      << std::right << std::setw(10) << p.threads;
            if (p.access_ok) {
                std::cout << std::fixed << std::setprecision(2)
                          << std::setw(13) << (static_cast<double>(p.working_set_bytes) / (1024.0 * 1024.0))
                          << std::setw(13) << (static_cast<double>(p.private_bytes) / (1024.0 * 1024.0))
                          << std::setw(13) << (p.user_time_ms + p.kernel_time_ms)
                          << std::setw(14) << "OK";
            } else {
                std::cout << std::setw(13) << "-"
                          << std::setw(13) << "-"
                          << std::setw(13) << "-"
                          << std::setw(14) << ("ERR_" + std::to_string(p.access_error));
            }
            std::cout << "\n";
        }
        ++shown;
    }

    std::cout << "\nSnapshot Summary: total=" << procs.size()
              << " accessible=" << accessible
              << " protected/denied=" << denied
              << " snapshot_ms=" << std::fixed << std::setprecision(3) << enum_ms << "\n";

    if (!cfg.csv_path.empty()) {
        bool write_hdr = false;
        {
            std::ifstream check(cfg.csv_path);
            write_hdr = !check.good() || check.peek() == std::ifstream::traits_type::eof();
        }
        std::ofstream out(cfg.csv_path, std::ios::out | std::ios::app);
        if (write_hdr) {
            out << "run,total_processes,accessible,denied,snapshot_ms,ram_used_mb,ram_total_mb\n";
        }
        out << cfg.run_id << "," << procs.size() << "," << accessible << "," << denied << ","
            << std::fixed << std::setprecision(4) << enum_ms << ","
            << (sys.total_phys_mb - sys.avail_phys_mb) << "," << sys.total_phys_mb << "\n";
    }
    return 0;
}

static int run_watch_mode(const Config& cfg) {
    if (cfg.watch_pid == 0) {
        std::cerr << "[ERROR] --watch-pid requires a valid non-zero PID\n";
        return 1;
    }

    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);

    std::ofstream csv_out;
    if (!cfg.csv_path.empty()) {
        bool write_hdr = false;
        {
            std::ifstream check(cfg.csv_path);
            write_hdr = !check.good() || check.peek() == std::ifstream::traits_type::eof();
        }
        csv_out.open(cfg.csv_path, std::ios::out | std::ios::app);
        if (write_hdr) {
            csv_out << "config,run,sample,pid,exe_name,threads,ws_mb,peak_ws_mb,private_mb,"
                    << "cpu_user_ms,cpu_kernel_ms,cpu_total_ms,delta_cpu_ms,query_ms,status\n";
        }
    }

    log_event("WATCH_START pid=" + std::to_string(cfg.watch_pid) +
              " intervalMs=" + std::to_string(cfg.interval_ms) +
              " samples=" + std::to_string(cfg.samples));

    double prev_cpu_ms = -1.0;
    int collected = 0;
    bool exited_detected = false;
    double sum_ws_mb = 0.0;
    double max_ws_mb = 0.0;
    double sum_query_ms = 0.0;
    double sum_threads = 0.0;
    double total_delta_cpu_ms = 0.0;

    for (int s = 1; s <= cfg.samples; ++s) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);

        DWORD threads = 0;
        std::string exe_name;
        bool in_snap = find_process_in_snapshot(cfg.watch_pid, threads, exe_name);

        if (!in_snap) {
            QueryPerformanceCounter(&t1);
            double qms = qpc_diff_ms(t0, t1, freq);
            exited_detected = true;
            log_event("WATCH_EXITED pid=" + std::to_string(cfg.watch_pid) +
                      " sample=" + std::to_string(s) + " reason=NOT_IN_SNAPSHOT");
            std::cout << "[INFO] Sample " << s << ": Process PID=" << cfg.watch_pid
                      << " disappeared (exited) during monitoring.\n";
            if (csv_out.is_open()) {
                csv_out << cfg.config_name << "," << cfg.run_id << "," << s << ","
                        << cfg.watch_pid << ",EXITED,0,0,0,0,0,0,0,0,"
                        << std::fixed << std::setprecision(4) << qms << ",PROCESS_EXITED\n";
            }
            break;
        }

        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, cfg.watch_pid);
        if (hProc == nullptr) {
            DWORD err = GetLastError();
            QueryPerformanceCounter(&t1);
            double qms = qpc_diff_ms(t0, t1, freq);
            log_event("WATCH_OPEN_FAIL pid=" + std::to_string(cfg.watch_pid) +
                      " func=OpenProcess err=" + std::to_string(err) +
                      " desc=\"" + win32_error_text(err) + "\"");
            std::cout << "[ERROR] OpenProcess(PID=" << cfg.watch_pid << ") failed: code=" << err
                      << " (" << win32_error_text(err) << ")\n";
            if (csv_out.is_open()) {
                csv_out << cfg.config_name << "," << cfg.run_id << "," << s << ","
                        << cfg.watch_pid << "," << exe_name << "," << threads << ",0,0,0,0,0,0,0,"
                        << std::fixed << std::setprecision(4) << qms << ",OPEN_ERR_" << err << "\n";
            }
            if (err == ERROR_INVALID_PARAMETER) {
                exited_detected = true;
            }
            break;
        }

        DWORD exit_code = 0;
        bool still_active = (GetExitCodeProcess(hProc, &exit_code) && exit_code == STILL_ACTIVE);

        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        bool mem_ok = GetProcessMemoryInfo(hProc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)) != 0;

        FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
        bool time_ok = GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser) != 0;

        CloseHandle(hProc);
        QueryPerformanceCounter(&t1);
        double qms = qpc_diff_ms(t0, t1, freq);

        if (!still_active) {
            exited_detected = true;
            log_event("WATCH_EXITED pid=" + std::to_string(cfg.watch_pid) +
                      " sample=" + std::to_string(s) + " exitCode=" + std::to_string(exit_code));
            std::cout << "[INFO] Sample " << s << ": Process PID=" << cfg.watch_pid
                      << " exited with code " << exit_code << ".\n";
            if (csv_out.is_open()) {
                csv_out << cfg.config_name << "," << cfg.run_id << "," << s << ","
                        << cfg.watch_pid << "," << exe_name << "," << threads << ",0,0,0,0,0,0,0,"
                        << std::fixed << std::setprecision(4) << qms << ",PROCESS_EXITED\n";
            }
            break;
        }

        double ws_mb = mem_ok ? static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0) : 0.0;
        double peak_ws_mb = mem_ok ? static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0) : 0.0;
        double priv_mb = mem_ok ? static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0) : 0.0;
        double user_ms = time_ok ? filetime_to_ms(ftUser) : 0.0;
        double kern_ms = time_ok ? filetime_to_ms(ftKernel) : 0.0;
        double cpu_total_ms = user_ms + kern_ms;
        double delta_cpu_ms = (prev_cpu_ms >= 0.0) ? std::max(0.0, cpu_total_ms - prev_cpu_ms) : 0.0;
        prev_cpu_ms = cpu_total_ms;

        ++collected;
        sum_ws_mb += ws_mb;
        if (ws_mb > max_ws_mb) max_ws_mb = ws_mb;
        sum_query_ms += qms;
        sum_threads += threads;
        total_delta_cpu_ms += delta_cpu_ms;

        log_event("WATCH_SAMPLE pid=" + std::to_string(cfg.watch_pid) +
                  " sample=" + std::to_string(s) +
                  " threads=" + std::to_string(threads) +
                  " wsMB=" + std::to_string(ws_mb) +
                  " cpuMs=" + std::to_string(cpu_total_ms) +
                  " queryMs=" + std::to_string(qms));

        if (csv_out.is_open()) {
            csv_out << cfg.config_name << "," << cfg.run_id << "," << s << ","
                    << cfg.watch_pid << "," << exe_name << "," << threads << ","
                    << std::fixed << std::setprecision(4)
                    << ws_mb << "," << peak_ws_mb << "," << priv_mb << ","
                    << user_ms << "," << kern_ms << "," << cpu_total_ms << ","
                    << delta_cpu_ms << "," << qms << ",OK\n";
        }

        if (s < cfg.samples) {
            Sleep(cfg.interval_ms);
        }
    }

    double avg_ws = collected > 0 ? sum_ws_mb / collected : 0.0;
    double avg_q = collected > 0 ? sum_query_ms / collected : 0.0;
    double avg_th = collected > 0 ? sum_threads / collected : 0.0;

    std::cout << std::fixed << std::setprecision(3)
              << "WatchSummary Config=" << cfg.config_name << " Run=" << cfg.run_id
              << " PID=" << cfg.watch_pid << " Samples=" << collected
              << " AvgThreads=" << avg_th
              << " AvgWsMB=" << avg_ws << " PeakWsMB=" << max_ws_mb
              << " DeltaCpuMs=" << total_delta_cpu_ms
              << " AvgQueryMs=" << avg_q
              << " Exited=" << (exited_detected ? "YES" : "NO") << "\n";

    log_event("WATCH_END pid=" + std::to_string(cfg.watch_pid) +
              " collected=" + std::to_string(collected) +
              " exited=" + std::string(exited_detected ? "YES" : "NO"));
    return 0;
}

static int run_protected_test() {
    std::cout << "=== Protected Process Access Handling Test ===\n";
    std::vector<ProcessInfo> procs;
    double enum_ms = 0.0;
    int accessible = 0, denied = 0;
    if (!enumerate_processes(procs, enum_ms, accessible, denied, "")) {
        return 1;
    }

    int shown_denied = 0;
    for (const auto& p : procs) {
        if (!p.access_ok && shown_denied < 8) {
            std::cout << "[PROTECTED] PID=" << p.pid << " (" << p.exe_name << ") -> "
                      << "OpenProcess() failed: code=" << p.access_error
                      << " (" << win32_error_text(p.access_error) << ")\n";
            log_event("OPEN_PROCESS pid=" + std::to_string(p.pid) +
                      " exe=" + p.exe_name + " status=ERROR err=" + std::to_string(p.access_error));
            ++shown_denied;
        }
    }
    std::cout << "Protected test result: total=" << procs.size()
              << " accessible=" << accessible
              << " denied/protected=" << denied
              << " (handled gracefully without crashes)\n";
    return 0;
}

static void print_usage() {
    std::cout << "Usage: procmon.exe [options]\n"
              << "  --list                 List running processes and system info (default)\n"
              << "  --watch-pid <pid>      Periodically monitor a single process by PID\n"
              << "  --test-protected       Verify graceful handling of protected system processes\n"
              << "  --interval <ms>        Polling interval in ms (default: 250)\n"
              << "  --samples <n>          Number of watch samples (default: 12)\n"
              << "  --filter <substr>      Case-insensitive executable name filter\n"
              << "  --accessible-only      Show only accessible processes\n"
              << "  --csv <file>           Append measurements to CSV file\n"
              << "  --config-name <str>    Label for CSV rows\n"
              << "  --run <n>              Run index\n"
              << "  --log <file>           Write event log to file\n"
              << "  --verbose              Print event logs to stdout\n";
}

int main(int argc, char* argv[]) {
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--list") cfg.mode = "list";
        else if (arg == "--watch-pid" && i + 1 < argc) {
            cfg.mode = "watch";
            cfg.watch_pid = static_cast<DWORD>(std::stoul(argv[++i]));
        }
        else if (arg == "--test-protected") cfg.mode = "test-protected";
        else if (arg == "--interval" && i + 1 < argc) cfg.interval_ms = static_cast<DWORD>(std::stoul(argv[++i]));
        else if (arg == "--samples" && i + 1 < argc) cfg.samples = std::stoi(argv[++i]);
        else if (arg == "--filter" && i + 1 < argc) cfg.filter = argv[++i];
        else if (arg == "--accessible-only") cfg.accessible_only = true;
        else if (arg == "--csv" && i + 1 < argc) cfg.csv_path = argv[++i];
        else if (arg == "--config-name" && i + 1 < argc) cfg.config_name = argv[++i];
        else if (arg == "--run" && i + 1 < argc) cfg.run_id = std::stoi(argv[++i]);
        else if (arg == "--log" && i + 1 < argc) cfg.log_path = argv[++i];
        else if (arg == "--verbose") cfg.verbose = true;
        else if (arg == "--help" || arg == "-h") { print_usage(); return 0; }
    }

    g_verbose = cfg.verbose;
    if (!cfg.log_path.empty()) {
        g_log_file.open(cfg.log_path, std::ios::out | std::ios::trunc);
    }

    int rc = 0;
    if (cfg.mode == "list") rc = run_list_mode(cfg);
    else if (cfg.mode == "watch") rc = run_watch_mode(cfg);
    else if (cfg.mode == "test-protected") rc = run_protected_test();

    if (g_log_file.is_open()) g_log_file.close();
    return rc;
}
