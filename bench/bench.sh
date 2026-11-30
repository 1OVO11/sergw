#!/bin/bash
# bench.sh - 三模型对比：各跑 REP 次，取中位数
#
# 环境：CH340 TX-RX 自环。gen_1k.py 往设备写，被测程序从设备读。
#
# 用法：
#   bash bench.sh                    # 默认 3 次 x 30 秒
#   DUR=60 REP=5 bash bench.sh       # 改时长和次数
set -u

DEV=${DEV:-/dev/ttyUSB0}
BAUD=${BAUD:-921600}
DUR=${DUR:-30}
REP=${REP:-3}
RATE=1000
OUT=${OUT:-bench-results}
MODELS=${MODELS:-"model_thread model_select model_epoll"}

mkdir -p "$OUT"

if [ ! -c "$DEV" ]; then
  echo "错误：$DEV 不存在。先在 Windows 里 usbipd attach --wsl --busid 2-4"
  exit 1
fi

echo "=== 三模型对比 ==="
echo "设备=$DEV  波特率=$BAUD  帧率=${RATE}Hz  时长=${DUR}s  重复=${REP}次"
echo ""

for m in $MODELS; do
  if [ ! -x "./$m" ]; then
    echo "[跳过] ./$m 不存在，先 make bench"
    continue
  fi
  echo "--- $m ---"
  for i in $(seq 1 "$REP"); do
    # 先起被测程序（它会把 tty 配成 raw），再灌数据
    timeout -s TERM "$DUR" "./$m" -d "$DEV" -b "$BAUD" -r "$RATE" \
            > "$OUT/$m.$i.txt" 2>&1 &
    bench_pid=$!
    sleep 0.5

    python3 gen_1k.py --out "$DEV" --rate "$RATE" \
            --duration $((DUR + 2)) --bps "$BAUD" --quiet \
            >/dev/null 2>&1 &
    feeder=$!

    wait "$bench_pid"
    kill "$feeder" 2>/dev/null
    wait "$feeder" 2>/dev/null

    cpu=$(grep -o 'cpu_pct=[0-9.]*'  "$OUT/$m.$i.txt" | head -1 | cut -d= -f2)
    p99=$(grep -o 'jitter_p99_us=[0-9]*' "$OUT/$m.$i.txt" | head -1 | cut -d= -f2)
    frm=$(grep -o 'frames=[0-9]*'    "$OUT/$m.$i.txt" | head -1 | cut -d= -f2)
    echo "  第 $i 次: frames=${frm:-?}  cpu=${cpu:-?}%  p99=${p99:-?}us"

    sleep 0.5
  done
  echo ""
done

echo "=== 汇总（中位数）==="
python3 - "$OUT" <<'PY'
import glob, os, re, sys, statistics

out = sys.argv[1]
rows = []

for path in sorted(glob.glob(os.path.join(out, "*.txt"))):
    name = os.path.basename(path).split(".")[0]
    text = open(path, encoding="utf-8", errors="replace").read()

    def pick(key):
        m = re.search(rf"{key}=([0-9.]+)", text)
        return float(m.group(1)) if m else None

    rows.append({
        "model":   name,
        "frames":  pick("frames"),
        "cpu_pct": pick("cpu_pct"),
        "p50":     pick("jitter_p50_us"),
        "p99":     pick("jitter_p99_us"),
        "sys":     pick("syscalls"),
    })

by_model = {}
for r in rows:
    by_model.setdefault(r["model"], []).append(r)

order = ["model_thread", "model_select", "model_epoll"]
names = [n for n in order if n in by_model] + \
        [n for n in by_model if n not in order]

print(f"{'模型':<16}{'帧数':>10}{'CPU%':>9}{'P50(us)':>10}{'P99(us)':>10}{'系统调用':>12}")
print("-" * 67)

for name in names:
    rs = by_model[name]

    def med(key):
        vals = [r[key] for r in rs if r[key] is not None]
        return statistics.median(vals) if vals else None

    def fmt(v, nd=0):
        return "-" if v is None else (f"{v:.{nd}f}" if nd else f"{v:.0f}")

    print(f"{name:<16}{fmt(med('frames')):>10}{fmt(med('cpu_pct'), 2):>9}"
          f"{fmt(med('p50')):>10}{fmt(med('p99')):>10}{fmt(med('sys')):>12}")
PY

echo ""
echo "原始输出在 $OUT/ ，写进 NOTES 3.9 之前先看一遍 frames 是否三版一致。"
