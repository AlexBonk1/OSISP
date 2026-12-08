import csv
import os
import statistics
from collections import defaultdict

LAB_DIR = os.path.dirname(os.path.abspath(__file__))

def load_grouped(csv_path, key_col):
    groups = defaultdict(list)
    order = []
    with open(csv_path, "r", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            k = row[key_col]
            if k not in groups:
                order.append(k)
            groups[k].append(row)
    result = []
    for k in order:
        rows = groups[k]
        agg = {key_col: k}
        for col in ["avg_rtt_ms", "avg_srv_sort_ms", "avg_net_ms", "throughput_mbs", "total_ms", "connect_ms"]:
            agg[col] = statistics.mean([float(r[col]) for r in rows])
        result.append(agg)
    return result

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

def write_chart1_rtt(grp, out_path):
    w, h = 760, 440
    ml, mr, mt, mb = 75, 30, 55, 85
    pw, ph = w - ml - mr, h - mt - mb
    max_y = max(r["avg_rtt_ms"] for r in grp) * 1.22
    if max_y < 0.1:
        max_y = 0.1

    out = [svg_header(w, h)]
    out.append(f'<text x="{w/2}" y="28" text-anchor="middle" class="title">Зависимость времени обработки запроса от размера массива (SEED = 8178)</text>\n')

    # Grid & Y ticks
    steps = 5
    for i in range(steps + 1):
        val = max_y * i / steps
        y = mt + ph - ph * (val / max_y)
        out.append(f'<line x1="{ml}" y1="{y:.1f}" x2="{ml+pw}" y2="{y:.1f}" stroke="#d9d9d9" stroke-dasharray="4,3"/>\n')
        out.append(f'<text x="{ml-10}" y="{y+4:.1f}" text-anchor="end" class="tick">{val:.2f}</text>\n')

    # Axes
    out.append(f'<line x1="{ml}" y1="{mt}" x2="{ml}" y2="{mt+ph}" stroke="#333" stroke-width="1.3"/>\n')
    out.append(f'<line x1="{ml}" y1="{mt+ph}" x2="{ml+pw}" y2="{mt+ph}" stroke="#333" stroke-width="1.3"/>\n')
    out.append(f'<text x="{ml+pw/2}" y="{h-38}" text-anchor="middle" class="axis">Размер массива, элементов</text>\n')
    out.append(f'<text x="22" y="{mt+ph/2}" text-anchor="middle" class="axis" transform="rotate(-90 22 {mt+ph/2})">Среднее время на 1 запрос, мс</text>\n')

    n = len(grp)
    bar_w = 88
    pts = []
    for i, r in enumerate(grp):
        cx = ml + pw * (i + 0.5) / n
        h_srv = ph * (r["avg_srv_sort_ms"] / max_y)
        h_net = ph * (r["avg_net_ms"] / max_y)
        y_srv = mt + ph - h_srv
        y_net = y_srv - h_net
        out.append(f'<rect x="{cx - bar_w/2:.1f}" y="{y_srv:.1f}" width="{bar_w}" height="{h_srv:.1f}" fill="#4C72B0"/>\n')
        out.append(f'<rect x="{cx - bar_w/2:.1f}" y="{y_net:.1f}" width="{bar_w}" height="{h_net:.1f}" fill="#DD8452"/>\n')
        y_tot = mt + ph - ph * (r["avg_rtt_ms"] / max_y)
        pts.append((cx, y_tot))
        out.append(f'<text x="{cx:.1f}" y="{y_tot - 9:.1f}" text-anchor="middle" class="val">{r["avg_rtt_ms"]:.3f} мс</text>\n')
        out.append(f'<text x="{cx:.1f}" y="{mt+ph+20}" text-anchor="middle" class="tick">N = {r["size"]}</text>\n')

    poly = " ".join(f"{x:.1f},{y:.1f}" for x, y in pts)
    out.append(f'<polyline fill="none" stroke="#C44E52" stroke-width="2.2" points="{poly}"/>\n')
    for x, y in pts:
        out.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="4.5" fill="#C44E52"/>\n')

    # Legend at bottom
    ly = h - 16
    out.append(f'<rect x="85" y="{ly-10}" width="14" height="10" fill="#4C72B0"/>\n')
    out.append(f'<text x="104" y="{ly}" class="leg">Сортировка на сервере</text>\n')
    out.append(f'<rect x="275" y="{ly-10}" width="14" height="10" fill="#DD8452"/>\n')
    out.append(f'<text x="294" y="{ly}" class="leg">Сетевой обмен и сериализация</text>\n')
    out.append(f'<line x1="510" y1="{ly-5}" x2="532" y2="{ly-5}" stroke="#C44E52" stroke-width="2.2"/>\n')
    out.append(f'<circle cx="521" cy="{ly-5}" r="3.5" fill="#C44E52"/>\n')
    out.append(f'<text x="538" y="{ly}" class="leg">Полный RTT</text>\n')

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

def write_chart2_throughput_clients(grp, grp_m, out_path):
    w, h = 820, 410
    out = [svg_header(w, h)]

    def draw_bar_panel(x0, y0, pw, ph, title, xlabel, ylabel, labels, values, colors, fmt):
        max_y = max(values) * 1.22
        if max_y <= 0:
            max_y = 1.0
        out.append(f'<text x="{x0+pw/2}" y="{y0-16}" text-anchor="middle" class="title">{title}</text>\n')
        for i in range(6):
            val = max_y * i / 5
            y = y0 + ph - ph * (val / max_y)
            out.append(f'<line x1="{x0}" y1="{y:.1f}" x2="{x0+pw}" y2="{y:.1f}" stroke="#d9d9d9" stroke-dasharray="4,3"/>\n')
            out.append(f'<text x="{x0-8}" y="{y+4:.1f}" text-anchor="end" class="tick">{val:.1f}</text>\n')
        out.append(f'<line x1="{x0}" y1="{y0}" x2="{x0}" y2="{y0+ph}" stroke="#333" stroke-width="1.3"/>\n')
        out.append(f'<line x1="{x0}" y1="{y0+ph}" x2="{x0+pw}" y2="{y0+ph}" stroke="#333" stroke-width="1.3"/>\n')
        out.append(f'<text x="{x0+pw/2}" y="{y0+ph+46}" text-anchor="middle" class="axis">{xlabel}</text>\n')
        out.append(f'<text x="{x0-48}" y="{y0+ph/2}" text-anchor="middle" class="axis" transform="rotate(-90 {x0-48} {y0+ph/2})">{ylabel}</text>\n')

        bw = 62
        for i, (lab, val) in enumerate(zip(labels, values)):
            cx = x0 + pw * (i + 0.5) / len(values)
            bh = ph * (val / max_y)
            by = y0 + ph - bh
            out.append(f'<rect x="{cx-bw/2:.1f}" y="{by:.1f}" width="{bw}" height="{bh:.1f}" fill="{colors[i % len(colors)]}"/>\n')
            out.append(f'<text x="{cx:.1f}" y="{by-7:.1f}" text-anchor="middle" class="val">{fmt.format(val)}</text>\n')
            out.append(f'<text x="{cx:.1f}" y="{y0+ph+20}" text-anchor="middle" class="tick">{lab}</text>\n')

    draw_bar_panel(
        70, 55, 310, 285,
        "Пропускная способность (1 клиент)",
        "Размер массива, элементов",
        "Пропускная способность, МБ/с",
        [f"N = {r['size']}" for r in grp],
        [r["throughput_mbs"] for r in grp],
        ["#4C72B0", "#55A868", "#8172B3"],
        "{:.1f}"
    )

    draw_bar_panel(
        480, 55, 310, 285,
        "Масштабирование (N = 5000)",
        "Число одновременных клиентов",
        "Средний RTT запроса, мс",
        [r["config"].replace("Clients=", "") + " кл." for r in grp_m],
        [r["avg_rtt_ms"] for r in grp_m],
        ["#4C72B0", "#55A868", "#C44E52"],
        "{:.3f}"
    )

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

def write_sequence_diagram(out_path):
    w, h = 760, 480
    out = [svg_header(w, h)]
    out.append(
        '<defs>\n'
        '  <marker id="arrB" markerWidth="10" markerHeight="7" refX="9" refY="3.5" orient="auto"><polygon points="0 0, 10 3.5, 0 7" fill="#1F4E79"/></marker>\n'
        '  <marker id="arrG" markerWidth="10" markerHeight="7" refX="9" refY="3.5" orient="auto"><polygon points="0 0, 10 3.5, 0 7" fill="#385723"/></marker>\n'
        '  <marker id="arrR" markerWidth="10" markerHeight="7" refX="9" refY="3.5" orient="auto"><polygon points="0 0, 10 3.5, 0 7" fill="#C00000"/></marker>\n'
        '  <marker id="arrK" markerWidth="10" markerHeight="7" refX="9" refY="3.5" orient="auto"><polygon points="0 0, 10 3.5, 0 7" fill="#555555"/></marker>\n'
        '</defs>\n'
    )
    out.append(f'<text x="{w/2}" y="26" text-anchor="middle" class="title">Диаграмма последовательности сетевого взаимодействия (TCP)</text>\n')

    # Lifelines
    cx1, cx2 = 175, 585
    out.append(f'<rect x="{cx1-75}" y="44" width="150" height="42" rx="6" fill="#DCE6F2" stroke="#2F5597" stroke-width="1.5"/>\n')
    out.append(f'<text x="{cx1}" y="62" text-anchor="middle" class="val">Клиент</text>\n')
    out.append(f'<text x="{cx1}" y="78" text-anchor="middle" class="tick">(client.exe)</text>\n')
    out.append(f'<line x1="{cx1}" y1="86" x2="{cx1}" y2="460" stroke="#2F5597" stroke-dasharray="6,4" stroke-width="1.3"/>\n')

    out.append(f'<rect x="{cx2-75}" y="44" width="150" height="42" rx="6" fill="#E2EFDA" stroke="#385723" stroke-width="1.5"/>\n')
    out.append(f'<text x="{cx2}" y="62" text-anchor="middle" class="val">Сервер</text>\n')
    out.append(f'<text x="{cx2}" y="78" text-anchor="middle" class="tick">(server.exe)</text>\n')
    out.append(f'<line x1="{cx2}" y1="86" x2="{cx2}" y2="460" stroke="#385723" stroke-dasharray="6,4" stroke-width="1.3"/>\n')

    def msg(y, x1, x2, text, color, marker, dashed=False):
        dash = ' stroke-dasharray="5,4"' if dashed else ''
        out.append(f'<line x1="{x1}" y1="{y}" x2="{x2}" y2="{y}" stroke="{color}" stroke-width="1.8"{dash} marker-end="url(#{marker})"/>\n')
        out.append(f'<text x="{(x1+x2)/2}" y="{y-7}" text-anchor="middle" class="tick" fill="{color}">{text}</text>\n')

    msg(120, cx1, cx2, "1. TCP connect() [SYN / SYN-ACK / ACK]", "#1F4E79", "arrB")
    out.append(f'<rect x="{cx2+12}" y="132" width="142" height="36" rx="4" fill="#F2F2F2" stroke="#888"/>\n')
    out.append(f'<text x="{cx2+83}" y="148" text-anchor="middle" class="tick">accept() -&gt; поток</text>\n')
    out.append(f'<text x="{cx2+83}" y="162" text-anchor="middle" class="tick">client_worker</text>\n')

    msg(188, cx1, cx2, "2. SORT_REQUEST [Len(4B) | Header(28B) | int32[N]]", "#1F4E79", "arrB")

    out.append(f'<rect x="{cx2+12}" y="202" width="142" height="64" rx="4" fill="#FFF2CC" stroke="#BF9000"/>\n')
    out.append(f'<text x="{cx2+83}" y="218" text-anchor="middle" class="tick">Проверка версии,</text>\n')
    out.append(f'<text x="{cx2+83}" y="233" text-anchor="middle" class="tick">1 &lt;= N &lt;= 5000,</text>\n')
    out.append(f'<text x="{cx2+83}" y="248" text-anchor="middle" class="tick">std::sort + дубликаты</text>\n')
    out.append(f'<text x="{cx2+83}" y="262" text-anchor="middle" class="tick">(замер QPC)</text>\n')

    msg(288, cx2, cx1, "3. SORT_RESPONSE [Len | Header(dups, sortUs) | sorted[N]]", "#385723", "arrG")

    out.append(f'<rect x="18" y="298" width="145" height="50" rx="4" fill="#E8F4FD" stroke="#2F5597"/>\n')
    out.append(f'<text x="90" y="315" text-anchor="middle" class="tick">Проверка: is_sorted,</text>\n')
    out.append(f'<text x="90" y="330" text-anchor="middle" class="tick">размер N, совпадение</text>\n')
    out.append(f'<text x="90" y="344" text-anchor="middle" class="tick">с локальной sort</text>\n')

    msg(372, cx1, cx2, "4. Некорректный запрос (N &gt; 5000 / неизвестный тип)", "#C00000", "arrR", dashed=True)
    msg(408, cx2, cx1, "5. ERROR_RESPONSE [Header(status_code) | UTF-8 msg]", "#C00000", "arrR", dashed=True)
    msg(445, cx1, cx2, "6. shutdown(SD_BOTH) + closesocket() [FIN / ACK]", "#555555", "arrK")

    out.append('</svg>\n')
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(out)

grp = load_grouped(os.path.join(LAB_DIR, "results_individual.csv"), "size")
grp_m = load_grouped(os.path.join(LAB_DIR, "results_multiclient.csv"), "config")

write_chart1_rtt(grp, os.path.join(LAB_DIR, "chart1_rtt_breakdown.svg"))
write_chart2_throughput_clients(grp, grp_m, os.path.join(LAB_DIR, "chart2_throughput_clients.svg"))
write_sequence_diagram(os.path.join(LAB_DIR, "diagram_sequence.svg"))
print("Lab 5 SVG charts and sequence diagram generated successfully.")
