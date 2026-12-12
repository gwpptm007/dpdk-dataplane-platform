"""编译单线程 CPU 对照实验，原始 CSV 写到标准输出，汇总写到标准错误。"""

import csv
from itertools import product
from pathlib import Path
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[3]
SOURCES = [
    "docs/learning/labs/burst_cost.c",
    "lib/dataplane/packet.c",
    "lib/dataplane/ipv6.c",
    "lib/dataplane/tunnel.c",
    "lib/dataplane/acl.c",
    "lib/control/rule.c",
    "lib/observability/stats.c",
]


def run_lab():
    with TemporaryDirectory(prefix="dppd-burst-") as directory:
        temp = Path(directory)
        # 本实验只需要 rte_common.h 的对齐声明，固定按 64 字节编译
        (temp / "rte_common.h").write_text(
            "#define __rte_cache_aligned __attribute__((aligned(64)))\n", encoding="ascii"
        )
        libs = []
        if sys.platform == "win32":
            (temp / "arpa").mkdir()
            (temp / "arpa/inet.h").write_text("#include <winsock2.h>\n", encoding="ascii")
            libs.append("-lws2_32")
        exe = temp / "burst_cost.exe"
        subprocess.run(
            ["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-I", str(temp), "-Iinclude",
             *SOURCES, *libs, "-o", str(exe)], cwd=ROOT, check=True
        )
        return subprocess.check_output([str(exe)], text=True)


def summarize(result):
    rows = list(csv.DictReader(result.splitlines()))
    for mode, limit in product(("batch", "group"), ("16", "32")):
        samples = [row for row in rows if row["burst"] == limit and row["stats"] == mode]
        if [int(row["round"]) for row in samples] != list(range(1, 9)):
            raise ValueError("每种批量上限都需要 8 轮数据")
        metrics = ("rx_mpps", "group_p50_us", "group_p95_us")
        summary = [f"{key}={median(float(row[key]) for row in samples):.4f}" for key in metrics]
        print(f"stats={mode} burst={limit}", *summary, file=sys.stderr)


if __name__ == "__main__":
    result = run_lab()
    summarize(result)
    sys.stdout.write(result)
