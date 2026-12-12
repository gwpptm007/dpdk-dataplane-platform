"""复跑三组 net_ring 闭环实验，或在本地复核已保存的 CSV"""

import argparse
import csv
import os
from pathlib import Path
import shlex
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parents[2]
CASES = {"base": (32, 64), "small": (16, 64), "tight": (32, 16)}
HEADER = "case,round,burst,capacity,windows,elapsed_ns,rx,tx,queue_drops,received,rx_batches,available".split(",")


def pkg_config(option):
    return subprocess.check_output(["pkg-config", option, "libdpdk"], text=True).strip()


def compile_lab(build, work):
    """链接项目的 dppd_core，编译输出与原始数据分开保存"""
    subprocess.run(["meson", "compile", "-C", build, "-j", "2", "dppd_core"],
                   cwd=ROOT, stdout=sys.stderr, check=True)
    ring = Path(pkg_config("--variable=libdir")) / "librte_net_ring.so"
    if not ring.is_file():
        raise SystemExit(f"需要动态链接的 net_ring 开发库 {ring}")
    exe = work / "throughput"
    subprocess.run(["cc", "-std=gnu11", "-O3", "-Wall", "-Wextra", "-pthread",
                    "-I", ROOT / "include", *shlex.split(pkg_config("--cflags")), LAB / "throughput.c",
                    build / "libdppd_core.a", ring, *shlex.split(pkg_config("--libs")), "-o", exe], check=True)
    return exe


def run(exe, cpus, name, number):
    """每个样本重新启动 EAL，固定主线程和 worker 所在的 CPU"""
    burst, capacity = CASES[name]
    command = [exe, f"--lcores=0@{cpus[0]},1@{cpus[1]}", "--main-lcore=0", "--no-pci", "--no-huge",
               "--no-telemetry", "-m", "64", f"--file-prefix={exe.parent.name}-{number}-{name}"]
    env = dict(os.environ, LAB_BURST=str(burst), LAB_CAPACITY=str(capacity))
    result = subprocess.run(command, cwd=exe.parent, env=env, timeout=60, capture_output=True, text=True)
    lines = [line[7:] for line in result.stdout.splitlines() if line.startswith("sample=")]
    if result.returncode or len(lines) != 1:
        raise SystemExit(f"{name} round={number} exit={result.returncode}\n{result.stdout}{result.stderr}")
    return [name, str(number), *lines[0].split(",")]


def collect(build, rounds):
    cpus = sorted(os.sched_getaffinity(0))
    if len(cpus) < 2:
        raise SystemExit("至少需要两个可用 CPU")
    print(f"main_cpu={cpus[0]} worker_cpu={cpus[1]} warmup=256 windows=4096 packets_per_window=64", file=sys.stderr)
    rows = []
    with TemporaryDirectory(prefix="dppd-perf-") as directory:
        exe = compile_lab(build, Path(directory))
        names = list(CASES)
        for number in range(1, rounds + 1):
            for name in names:
                rows.append(run(exe, cpus, name, number))
            # 每轮换一个先跑的配置
            names = names[1:] + names[:1]
    return rows


def analyze(rows, rounds):
    """先核对每轮收发、丢弃和批数，再按实际出环的包数计算速率"""
    rates = {name: {} for name in CASES}
    for row in rows:
        if len(row) != len(HEADER) or row[0] not in rates:
            raise ValueError(f"样本格式错误 {row}")
        name = row[0]
        number, burst, capacity, windows, ns, rx, tx, drops, received, batches, available = map(int, row[1:])
        if number not in range(1, rounds + 1) or number in rates[name]:
            raise ValueError(f"轮次越界或重复 {row}")
        if not ((burst, capacity) == CASES[name] and ns > 0 and windows == 4096 and available == 1024
                and rx == windows * 64 == batches * burst and tx == received == windows * capacity
                and rx == tx + drops):
            raise ValueError(f"收发记录与实验条件不一致 {row}")
        rates[name][number] = received * 1000 / ns
    for name, samples in rates.items():
        if len(samples) != rounds:
            raise ValueError(f"{name} 缺少样本")
        values = samples.values()
        print(f"{name} n={rounds} Mpps median={median(values):.6f} min={min(values):.6f} max={max(values):.6f}",
              file=sys.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-perf")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--analyze", type=Path, help="只复算给定 CSV，无需 DPDK")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("轮数必须为正")
    if args.analyze:
        with args.analyze.open(encoding="utf-8-sig", newline="") as data:
            reader = csv.reader(data)
            if next(reader, None) != HEADER:
                parser.error("CSV 列名或顺序不匹配")
            analyze(list(reader), args.rounds)
    else:
        if sys.platform != "linux":
            parser.error("复跑实验需要 Linux 和 DPDK 开发环境")
        samples = collect(args.build_dir.resolve(), args.rounds)
        analyze(samples, args.rounds)
        csv.writer(sys.stdout, lineterminator="\n").writerows([HEADER, *samples])
