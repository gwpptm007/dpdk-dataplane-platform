"""在 Linux 上重复运行双 worker 实验，每次启动独立的 EAL 进程"""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parents[2]


def pkg_config(option):
    return subprocess.check_output(["pkg-config", option, "libdpdk"], text=True).strip()


def compile_lab(build, work):
    """使用当前项目的核心库和 DPDK 的 net_ring 驱动"""
    subprocess.run(["meson", "compile", "-C", build, "-j", "2", "dppd_core"], cwd=ROOT, check=True)
    ring = Path(pkg_config("--variable=libdir")) / "librte_net_ring.so"
    if not ring.is_file():
        raise SystemExit(f"需要 net_ring 开发库 {ring}")
    exe = work / "multicore"
    subprocess.run(["cc", "-std=gnu11", "-O0", "-g", "-Wall", "-Wextra", "-pthread",
                    "-I", ROOT / "include", *shlex.split(pkg_config("--cflags")), LAB / "multicore.c",
                    build / "libdppd_core.a", ring, *shlex.split(pkg_config("--libs")), "-o", exe], check=True)
    return exe


def run(exe, cpus, iteration):
    """核对两条队列各自的输出、旧表回收时机和停机后的计数"""
    mapping = ",".join(f"{lcore}@{cpu}" for lcore, cpu in enumerate(cpus))
    command = [exe, f"--lcores={mapping}", "--main-lcore=0", "--no-pci", "--no-huge",
               "--no-telemetry", "-m", "64", f"--file-prefix={exe.parent.name}-{iteration}"]
    result = subprocess.run(command, cwd=exe.parent, capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise SystemExit(f"run={iteration} exit={result.returncode}\n{result.stdout}{result.stderr}")
    lines = [line for line in result.stdout.splitlines()
             if line.startswith(("running=", "old ", "paused ", "new ", "resumed ", "q0 ", "q1 ", "total "))]
    match = re.fullmatch(r"running=2 main=0 q0_lcore=(\d+) q1_lcore=(\d+)", lines[0]) if lines else None
    if not match or set(match.groups()) != {"1", "2"}:
        raise SystemExit(f"worker 核分配与预期不符\n{result.stdout}")
    expected = [
        f"old q0=A q1=B_pending held_lcore={match[2]} retired=0",
        "paused q0_rx=3 q0_tx=2 q0_drop=1 q1_rx=0 q1_tx=0",
        "new q0=AD q1=B_pending heartbeat0=advanced retired=1",
        "resumed q0=AD q1=BF heartbeat1=advanced retired=0 running=2",
        "q0 rx=3 tx=2 rule_drops=1 state=STOPPED",
        "q1 rx=3 tx=2 rule_drops=1 state=STOPPED",
        "total rx=6 tx=4 hits=2 hit_bytes=128 available=1024",
    ]
    if lines[1:] != expected:
        raise SystemExit(f"run={iteration} 记录与预期不符\n{result.stdout}")
    if iteration == 1:
        print(f"lcores={mapping}", *lines, sep="\n")
    print(f"run={iteration} verified")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--repeat", type=int, default=5, help="独立进程运行次数，默认 5 次")
    args = parser.parse_args()
    if sys.platform != "linux" or args.repeat < 1:
        parser.error("需要 Linux，运行次数至少为 1")
    cpus = sorted(os.sched_getaffinity(0))[:3]
    if len(cpus) < 3:
        parser.error("需要三个可用 CPU，主线程和两个 worker 各用一个")
    with TemporaryDirectory(prefix="dppd-multicore-") as directory:
        binary = compile_lab(args.build_dir.resolve(), Path(directory))
        for iteration in range(1, args.repeat + 1):
            run(binary, cpus, iteration)
