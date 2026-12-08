import os
import subprocess
import time
import sys

LAB_DIR = os.path.dirname(os.path.abspath(__file__))
SERVER_EXE = os.path.join(LAB_DIR, "server.exe")
CLIENT_EXE = os.path.join(LAB_DIR, "client.exe")

HOST = "127.0.0.1"
PORT_STD = 20000
PORT_IND = 20074  # 20000 + STUDENT_ID (074)
SEED_STD = 1000
SEED_IND = 1000 + 74 * 97  # 8178

SIZES = [100, 1000, 5000]
REQUESTS_PER_RUN = 50
RUNS = 3

def clean_file(path):
    if os.path.exists(path):
        os.remove(path)

def run_series(port, seed, csv_name, series_label):
    csv_path = os.path.join(LAB_DIR, csv_name)
    log_path = os.path.join(LAB_DIR, f"server_{series_label}.log")
    clean_file(csv_path)
    clean_file(log_path)

    print(f"\n=== Starting server for {series_label} series on {HOST}:{port} (SEED={seed}) ===")
    srv = subprocess.Popen(
        [SERVER_EXE, "--host", HOST, "--port", str(port), "--timeout", "10000", "--log", log_path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    time.sleep(0.4)
    try:
        for size in SIZES:
            for run in range(1, RUNS + 1):
                cmd = [
                    CLIENT_EXE,
                    "--host", HOST,
                    "--port", str(port),
                    "--id", "1",
                    "--size", str(size),
                    "--requests", str(REQUESTS_PER_RUN),
                    "--seed", str(seed),
                    "--csv", csv_path,
                    "--config-name", f"N={size}",
                    "--run", str(run),
                ]
                res = subprocess.run(cmd, capture_output=True, text=True, check=True)
                print(res.stdout.strip())
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=3)
        except subprocess.TimeoutExpired:
            srv.kill()

def run_multiclient_and_errors():
    csv_multi = os.path.join(LAB_DIR, "results_multiclient.csv")
    log_path = os.path.join(LAB_DIR, "server_multi.log")
    err_log = os.path.join(LAB_DIR, "error_tests.txt")
    clean_file(csv_multi)
    clean_file(log_path)

    print(f"\n=== Starting server for multi-client & error tests on {HOST}:{PORT_IND} ===")
    srv = subprocess.Popen(
        [SERVER_EXE, "--host", HOST, "--port", str(PORT_IND), "--timeout", "10000", "--log", log_path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    time.sleep(0.4)
    try:
        # Protocol error test suite
        res_err = subprocess.run(
            [CLIENT_EXE, "--host", HOST, "--port", str(PORT_IND), "--id", "99", "--test-errors"],
            capture_output=True,
            text=True,
        )
        print(res_err.stdout.strip())
        with open(err_log, "w", encoding="utf-8") as f:
            f.write(res_err.stdout)
        if res_err.returncode != 0:
            raise RuntimeError("Protocol error tests failed!")

        # Multi-client concurrency test: 1, 3, 5 simultaneous client.exe processes, N=5000, 3 runs each
        for num_clients in [1, 3, 5]:
            for run in range(1, RUNS + 1):
                procs = []
                t0 = time.perf_counter()
                for cid in range(1, num_clients + 1):
                    p = subprocess.Popen(
                        [
                            CLIENT_EXE,
                            "--host", HOST,
                            "--port", str(PORT_IND),
                            "--id", str(cid),
                            "--size", "5000",
                            "--requests", str(REQUESTS_PER_RUN),
                            "--seed", str(SEED_IND),
                            "--csv", csv_multi,
                            "--config-name", f"Clients={num_clients}",
                            "--run", str(run),
                        ],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        text=True,
                    )
                    procs.append(p)
                for p in procs:
                    out, err = p.communicate()
                    if p.returncode != 0:
                        raise RuntimeError(f"Client failed: {err}\n{out}")
                elapsed_ms = (time.perf_counter() - t0) * 1000.0
                print(f"Multi-client={num_clients} Run={run} WallTime={elapsed_ms:.2f} ms (all OK)")
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=3)
        except subprocess.TimeoutExpired:
            srv.kill()

if __name__ == "__main__":
    run_series(PORT_STD, SEED_STD, "results_standard.csv", "std")
    run_series(PORT_IND, SEED_IND, "results_individual.csv", "ind")
    run_multiclient_and_errors()
    print("\nAll Lab 5 experiments completed successfully.")
