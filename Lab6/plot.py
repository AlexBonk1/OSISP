import csv
import os
import statistics
from collections import defaultdict

LAB_DIR = os.path.dirname(os.path.abspath(__file__))

def svg_header(w, h):
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">\n'
        f'<style>\n'
        f'  text {{ font-family: "Times New Roman", serif; fill: #1a1a1a; }}\n'
        f'  .title {{ font-size: 15px; font-weight: bold; }}\n'
        f'  .axis {{ font-size: 13px; }}\n'
        f'  .tick {{ font-size: 12px; }}\n'
        f'  .val {{ font-size: 12px; font-weight: bold; }}\n'
        f'  .leg {{ font-size: 12px; }}\n'
        f'</style>\n'
        f'<rect width="{w}" height="{h}" fill="#ffffff"/>\n'
    )

def load_watch_summary(csv_path):
    # Group by (config, run) first, then aggregate across runs
    by_run = defaultdict(list)
    with open(csv_path, "r", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if row["status"] == "OK":
                by_run[(row["config"], int(row["run"]))].append(row)

    by_cfg = defaultdict(list)
    for (cfg, run), rows in by_run.items():
        by_cfg[cfg].append({
            "run": run,
            "avg_ws_mb": statistics.mean(float(r["ws_mb"]) for r in rows),
            "peak_ws_mb": max(float(r["peak_ws_mb"]) for r in rows),
            "avg_threads": statistics.mean(float(r["threads"]) for r in rows),
            "delta_cpu_ms": sum(float(r["delta_cpu_ms"]) for r in rows),
            "avg_query_ms": statistics.mean(float(r["query_ms"]) for r in rows),
        })

    order = ["low", "medium", "high"]
    summary = []
    for cfg in order:
        runs = by_cfg[cfg]
        summary.append({
            "config": cfg,
            "avg_ws_mb": statistics.mean(x["avg_ws_mb"] for x in runs),
            "avg_threads": statistics.mean(x["avg_threads"] for x in runs),
            "delta_cpu_ms": statistics.mean(x["delta_cpu_ms"] for x in runs),
            "avg_query_ms": statistics.mean(x["avg_query_ms"] for x in runs),
        })
    return summary

def write_chart1_query_and_cpu(summary, out_path):
    w, h = 820, 410
    out = [svg_header(w, h)]
    labels_ru = {"low": "Малая", "medium": "Средняя", "high": "Повышенная"}
    labels = [labels_ru[s["config"]] for s in summary]

    def draw_panel(x0, y0, pw, ph, title, xlabel, ylabel, values, colors, fmt):
        max_y = max(values) * 1.22
        if max_y <= 0:
            max_y = 1.0
        out.append(f'<text x="{x0+pw/2}" y="{y0-16}" text-anchor="middle" class="title">{title}</text>\n')
        for i in range(6):
            val = max_y * i / 5
            y = y0 + ph - ph * (val / max_y)
            out.append(f'<line x1="{x0}" y1="{y:.1f}" x2="{x0+pw}" y2="{y:.1f}" stroke="#d9d9d9" stroke-dasharray="4,3"/>\n')
            out.append(f'<text x="{x0-8}" y="{y+4:.1f}" text-anchor="end" class="tick">{fmt.format(val)}</text>\n')
        out.append(f'<line x1="{x0}" y1="{y0}" x2="{x0}" y2="{y0+ph}" stroke="#333" stroke-width="1.3"/>\n')
        out.append(f'<line x1="{x0}" y1="{y0+ph}" x2="{x0+pw}" y2="{y0+ph}" stroke="#333" stroke-width="1.3"/>\n')
        out.append(f'<text x="{x0+pw/2}" y="{y0+ph+46}" text-anchor="middle" class="axis">{xlabel}</text>\n')
        out.append(f'<text x="{x0-50}" y="{y0+ph/2}" text-anchor="middle" class="axis" transform="rotate(-90 {x0-50} {y0+ph/2})">{ylabel}</text>\n')

        bw = 62
        for i, (lab, val) in enumerate(zip(labels, values)):
            cx = x0 + pw * (i + 0.5) / len(values)
            bh = ph * (val / max_y)
            by = y0 + ph - bh
            out.append(f'<rect x="{cx-bw/2:.1f}" y="{by:.1f}" width="{bw}" height="{bh:.1f}" fill="{colors[i]}"/>\n')
            out.append(f'<text x="{cx:.1f}" y="{by-7:.1f}" text-anchor="middle" class="val">{fmt.format(val)}</text>\n')
            out.append(f'<text x="{cx:.1f}" y="{y0+ph+20}" text-anchor="middle" class="tick">{lab}</text>\n')

    draw_panel(
        74, 55, 305, 285,
        "Время одного замера процесса",
        "Уровень нагрузки тестового процесса",
        "Среднее время опроса, мс",
        [s["avg_query_ms"] for s in summary],
        ["#4C72B0", "#55A868", "#C44E52"],
        "{:.2f}"
    )

    draw_panel(
        486, 55, 305, 285,
        "Процессорное время за наблюдение",
        "Уровень нагрузки тестового процесса",
        "Прирост CPU-времени, мс",
        [s["delta_cpu_ms"] for s in summary],
        ["#4C72B0", "#DD8452", "#C44E52"],
        "{:.0f}"
    )

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

def write_chart2_memory_dynamics(csv_path, out_path):
    # Plot Working Set (MB) across samples 1..10 for Run 1 of low, medium, high
    series = defaultdict(list)
    with open(csv_path, "r", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if int(row["run"]) == 1 and row["status"] == "OK":
                series[row["config"]].append((int(row["sample"]), float(row["ws_mb"])))

    w, h = 760, 430
    ml, mr, mt, mb = 75, 30, 52, 82
    pw, ph = w - ml - mr, h - mt - mb
    all_vals = [v for pts in series.values() for _, v in pts]
    max_y = max(all_vals) * 1.18 if all_vals else 100.0

    out = [svg_header(w, h)]
    out.append(f'<text x="{w/2}" y="28" text-anchor="middle" class="title">Динамика рабочего набора памяти (Working Set) при разных нагрузках (SEED = 8178)</text>\n')

    for i in range(6):
        val = max_y * i / 5
        y = mt + ph - ph * (val / max_y)
        out.append(f'<line x1="{ml}" y1="{y:.1f}" x2="{ml+pw}" y2="{y:.1f}" stroke="#d9d9d9" stroke-dasharray="4,3"/>\n')
        out.append(f'<text x="{ml-10}" y="{y+4:.1f}" text-anchor="end" class="tick">{val:.0f}</text>\n')

    for s in range(1, 11):
        x = ml + pw * (s - 1) / 9
        out.append(f'<line x1="{x:.1f}" y1="{mt}" x2="{x:.1f}" y2="{mt+ph}" stroke="#efefef"/>\n')
        out.append(f'<text x="{x:.1f}" y="{mt+ph+19}" text-anchor="middle" class="tick">{s}</text>\n')

    out.append(f'<line x1="{ml}" y1="{mt}" x2="{ml}" y2="{mt+ph}" stroke="#333" stroke-width="1.3"/>\n')
    out.append(f'<line x1="{ml}" y1="{mt+ph}" x2="{ml+pw}" y2="{mt+ph}" stroke="#333" stroke-width="1.3"/>\n')
    out.append(f'<text x="{ml+pw/2}" y="{h-36}" text-anchor="middle" class="axis">Номер отсчёта (интервал 250 мс)</text>\n')
    out.append(f'<text x="22" y="{mt+ph/2}" text-anchor="middle" class="axis" transform="rotate(-90 22 {mt+ph/2})">Объём Working Set, МБ</text>\n')

    styles = [
        ("low", "#4C72B0", "Малая нагрузка (1 поток, ~16 МБ)"),
        ("medium", "#55A868", "Средняя нагрузка (3 потока, ~64 МБ)"),
        ("high", "#C44E52", "Повышенная нагрузка (6 потоков, ~192 МБ)"),
    ]
    for cfg, color, _ in styles:
        pts = sorted(series.get(cfg, []))
        if not pts:
            continue
        coords = [(ml + pw * (s - 1) / 9, mt + ph - ph * (v / max_y)) for s, v in pts]
        poly = " ".join(f"{x:.1f},{y:.1f}" for x, y in coords)
        out.append(f'<polyline fill="none" stroke="{color}" stroke-width="2.4" points="{poly}"/>\n')
        for x, y in coords:
            out.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="4" fill="{color}"/>\n')

    ly = h - 14
    lx = 65
    for _, color, label in styles:
        out.append(f'<line x1="{lx}" y1="{ly-5}" x2="{lx+20}" y2="{ly-5}" stroke="{color}" stroke-width="2.5"/>\n')
        out.append(f'<circle cx="{lx+10}" cy="{ly-5}" r="3.5" fill="{color}"/>\n')
        out.append(f'<text x="{lx+26}" y="{ly}" class="leg">{label}</text>\n')
        lx += 225

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

def write_architecture_diagram(out_path):
    w, h = 760, 390
    out = [svg_header(w, h)]
    out.append(
        '<defs>\n'
        '  <marker id="arr" markerWidth="10" markerHeight="7" refX="9" refY="3.5" orient="auto"><polygon points="0 0, 10 3.5, 0 7" fill="#333333"/></marker>\n'
        '</defs>\n'
    )
    out.append(f'<text x="{w/2}" y="26" text-anchor="middle" class="title">Архитектура утилиты мониторинга ресурсов процессов (procmon.exe)</text>\n')

    def box(x, y, bw, bh, title, sub, fill, stroke):
        out.append(f'<rect x="{x}" y="{y}" width="{bw}" height="{bh}" rx="6" fill="{fill}" stroke="{stroke}" stroke-width="1.5"/>\n')
        out.append(f'<text x="{x+bw/2}" y="{y+20}" text-anchor="middle" class="val">{title}</text>\n')
        for idx, line in enumerate(sub):
            out.append(f'<text x="{x+bw/2}" y="{y+36+idx*15}" text-anchor="middle" class="tick">{line}</text>\n')

    box(255, 44, 250, 56, "Точка входа (CLI-контроллер)", ["Разбор --list / --watch-pid / --test-protected", "Инициализация журнала и CSV"], "#DCE6F2", "#2F5597")

    box(30, 138, 210, 74, "Сбор системных сведений", ["GetNativeSystemInfo()", "GlobalMemoryStatusEx()", "GetTickCount64()"], "#E2EFDA", "#385723")
    box(275, 138, 210, 74, "Снимок процессов (Toolhelp32)", ["CreateToolhelp32Snapshot()", "Process32First() / Next()", "PID, имя, cntThreads"], "#FFF2CC", "#BF9000")
    box(520, 138, 210, 74, "Метрики процесса (PSAPI)", ["OpenProcess() + проверка прав", "GetProcessMemoryInfo()", "GetProcessTimes() + ExitCode"], "#FCE4D6", "#C55A11")

    box(110, 260, 240, 72, "Периодический наблюдатель", ["Цикл опроса с интервалом T", "Замер QPC, расчёт delta CPU", "Детекция завершения процесса"], "#EDEDED", "#595959")
    box(410, 260, 240, 72, "Обработка ошибок и вывод", ["FormatMessageA / GetLastError()", "Изоляция ERROR_ACCESS_DENIED", "Таблица, журнал, экспорт CSV"], "#E8F4FD", "#2F5597")

    # Arrows
    out.append('<line x1="320" y1="100" x2="135" y2="138" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')
    out.append('<line x1="380" y1="100" x2="380" y2="138" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')
    out.append('<line x1="440" y1="100" x2="625" y2="138" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')

    out.append('<line x1="350" y1="212" x2="250" y2="260" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')
    out.append('<line x1="580" y1="212" x2="330" y2="260" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')
    out.append('<line x1="625" y1="212" x2="550" y2="260" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')
    out.append('<line x1="350" y1="296" x2="410" y2="296" stroke="#333" stroke-width="1.5" marker-end="url(#arr)"/>\n')

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

summary = load_watch_summary(os.path.join(LAB_DIR, "results_watch_individual.csv"))
write_chart1_query_and_cpu(summary, os.path.join(LAB_DIR, "chart1_query_cpu.svg"))
write_chart2_memory_dynamics(os.path.join(LAB_DIR, "results_watch_individual.csv"), os.path.join(LAB_DIR, "chart2_memory_dynamics.svg"))
write_architecture_diagram(os.path.join(LAB_DIR, "diagram_architecture.svg"))
print("Lab 6 SVG charts and architecture diagram generated successfully.")
