#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

struct WorkloadParams {
    int threads = 1;
    size_t mem_mb = 16;
    int sleep_ms = 25;
    int inner_iters = 50000;
    DWORD duration_ms = 3500;
    uint32_t seed = 8178;
};

static std::atomic<bool> g_stop{false};
static volatile double g_sink = 0.0;

struct WorkerArg {
    int worker_id;
    WorkloadParams params;
};

static DWORD WINAPI worker_proc(LPVOID param) {
    WorkerArg* arg = static_cast<WorkerArg*>(param);
    int wid = arg->worker_id;
    WorkloadParams p = arg->params;
    delete arg;

    size_t bytes_per_thread = (p.mem_mb * 1024ULL * 1024ULL) / static_cast<size_t>(p.threads);
    std::vector<uint8_t> mem(bytes_per_thread, 0);

    std::mt19937 rng(p.seed + static_cast<uint32_t>(wid * 131));
    for (size_t i = 0; i < mem.size(); i += 4096) {
        mem[i] = static_cast<uint8_t>(rng() & 0xFF);
    }

    double acc = static_cast<double>(wid + 1);
    while (!g_stop.load()) {
        for (int i = 0; i < p.inner_iters; ++i) {
            acc = std::sin(acc + 0.001) + std::cos(acc * 0.5);
            if ((i & 4095) == 0 && !mem.empty()) {
                size_t idx = (static_cast<size_t>(i) * 4096ULL) % mem.size();
                mem[idx] ^= static_cast<uint8_t>(i & 0xFF);
            }
        }
        g_sink = acc;
        if (p.sleep_ms > 0) {
            Sleep(p.sleep_ms);
        }
    }
    return 0;
}

int main(int argc, char* argv[]) {
    std::string level = "low";
    WorkloadParams p;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--level" && i + 1 < argc) level = argv[++i];
        else if (arg == "--duration" && i + 1 < argc) p.duration_ms = static_cast<DWORD>(std::stoul(argv[++i]));
        else if (arg == "--seed" && i + 1 < argc) p.seed = static_cast<uint32_t>(std::stoul(argv[++i]));
    }

    if (level == "low") {
        p.threads = 1;
        p.mem_mb = 16;
        p.sleep_ms = 25;
        p.inner_iters = 40000;
    } else if (level == "medium") {
        p.threads = 3;
        p.mem_mb = 64;
        p.sleep_ms = 8;
        p.inner_iters = 160000;
    } else if (level == "high") {
        p.threads = 6;
        p.mem_mb = 192;
        p.sleep_ms = 0;
        p.inner_iters = 300000;
    }

    std::vector<HANDLE> handles;
    handles.reserve(static_cast<size_t>(p.threads));
    for (int i = 0; i < p.threads; ++i) {
        WorkerArg* arg = new WorkerArg{i, p};
        HANDLE h = CreateThread(nullptr, 0, worker_proc, arg, 0, nullptr);
        if (h != nullptr) {
            handles.push_back(h);
        } else {
            delete arg;
        }
    }

    Sleep(p.duration_ms);
    g_stop.store(true);

    if (!handles.empty()) {
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE, 5000);
        for (HANDLE h : handles) CloseHandle(h);
    }
    return 0;
}
