import os
import subprocess
import time

LAB_DIR = os.path.dirname(os.path.abspath(__file__))
PROCMON = os.path.join(LAB_DIR, "procmon.exe")
WORKLOAD = os.path.join(LAB_DIR, "workload.exe")

SEED_STD = 1000
SEED_IND = 1000 + 74 * 97  # 8178
LEVELS = ["low", "medium", "high"]
RUNS = 3

def clean_file(p):
    if os.path.exists(p):
        os.remove(p)

def run_snapshot_series():
    csv_path = os.path.join(LAB_DIR, "results_snapshot.csv")
    clean_file(csv_path)
    print("\n=== Full Process Snapshot Series (3 runs) ===")
    for r in range(1, RUNS + 1):
        res = subprocess.run(
            [PROCMON, "--list", "--csv", csv_path, "--run", str(r), "--log", os.path.join(LAB_DIR, "procmon_list.log")],
            capture_output=True, text=True, check=True
        )
        lines = [ln for ln in res.stdout.splitlines() if "Computer:" in ln or "Snapshot Summary:" in ln]
        print(f"Run {r}: " + " | ".join(lines))

def run_watch_series(seed, csv_name, label):
    csv_path = os.path.join(LAB_DIR, csv_name)
    clean_file(csv_path)
    print(f"\n=== Watch Series ({label}, SEED={seed}) ===")
    for level in LEVELS:
        for r in range(1, RUNS + 1):
            w = subprocess.Popen(
                [WORKLOAD, "--level", level, "--duration", "4200", "--seed", str(seed)],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
            )
            time.sleep(0.35)  # allow workload threads & memory allocation to stabilize
            try:
                res = subprocess.run(
                    [
                        PROCMON,
                        "--watch-pid", str(w.pid),
                        "--interval", "250",
                        "--samples", "10",
                        "--csv", csv_path,
                        "--config-name", level,
                        "--run", str(r),
                        "--log", os.path.join(LAB_DIR, f"watch_{label}_{level}.log")
                    ],
                    capture_output=True, text=True, check=True
                )
                print(res.stdout.strip())
            finally:
                try:
                    w.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    w.kill()

def run_edge_case_tests():
    print("\n=== Edge-Case Tests: Protected Processes & Disappearing Process ===")
    # 1. Protected processes
    res_prot = subprocess.run(
        [PROCMON, "--test-protected", "--log", os.path.join(LAB_DIR, "protected_test.log")],
        capture_output=True, text=True, check=True
    )
    print(res_prot.stdout.strip())
    with open(os.path.join(LAB_DIR, "test_protected.txt"), "w", encoding="utf-8") as f:
        f.write(res_prot.stdout)

    # 2. Process disappearing during monitoring
    csv_dis = os.path.join(LAB_DIR, "results_disappear.csv")
    clean_file(csv_dis)
    w = subprocess.Popen(
        [WORKLOAD, "--level", "low", "--duration", "1100", "--seed", str(SEED_IND)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )
    time.sleep(0.25)
    try:
        res_dis = subprocess.run(
            [
                PROCMON,
                "--watch-pid", str(w.pid),
                "--interval", "250",
                "--samples", "10",
                "--csv", csv_dis,
                "--config-name", "disappear_test",
                "--run", "1",
                "--log", os.path.join(LAB_DIR, "disappear_test.log")
            ],
            capture_output=True, text=True, check=True
        )
        print(res_dis.stdout.strip())
        with open(os.path.join(LAB_DIR, "test_disappear.txt"), "w", encoding="utf-8") as f:
            f.write(res_dis.stdout)
    finally:
        try:
            w.wait(timeout=4)
        except subprocess.TimeoutExpired:
            w.kill()

if __name__ == "__main__":
    run_snapshot_series()
    run_watch_series(SEED_STD, "results_watch_standard.csv", "std")
    run_watch_series(SEED_IND, "results_watch_individual.csv", "ind")
    run_edge_case_tests()
    print("\nAll Lab 6 experiments completed successfully.")
