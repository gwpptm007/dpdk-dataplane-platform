"""在 Linux 上用两个 net_ring 网口测试项目 worker 的三种发送结果"""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parents[2]


def pkg_config(option):
    return subprocess.check_output(["pkg-config", option, "libdpdk"], text=True).strip()


def compile_lab(build, work):
    """实验和正式程序链接同一个 dppd_core，保留断言和调试信息"""
    subprocess.run(["meson", "compile", "-C", build, "-j", "2", "dppd_core"], cwd=ROOT, check=True)
    ring = Path(pkg_config("--variable=libdir")) / "librte_net_ring.so"
    if not ring.is_file():
        raise SystemExit(f"需要动态链接的 net_ring 开发库 {ring}")
    exe = work / "pmd_io"
    subprocess.run(["cc", "-std=gnu11", "-O0", "-g", "-Wall", "-Wextra", "-pthread",
                    "-I", ROOT / "include", *shlex.split(pkg_config("--cflags")), LAB / "pmd_io.c",
                    build / "libdppd_core.a", ring, *shlex.split(pkg_config("--libs")), "-ldl", "-o", exe], check=True)
    return exe


def run(exe, cpus, use_gdb):
    """从本进程允许使用的 CPU 中选两个，分别运行主线程和 worker"""
    command = [exe, f"--lcores=0@{cpus[0]},1@{cpus[1]}", "--main-lcore=0", "--no-pci", "--no-huge",
               "--no-telemetry", "-m", "64", f"--file-prefix={exe.parent.name}"]
    if use_gdb:
        from run_linux_debug import debugger, location
        # 只在驱动返回后读取局部变量，空轮询不会命中这里
        where = location("lib/dataplane/worker.c", "static void flush_egress(", "output->tx_packets += sent;")
        command = debugger(exe.parent, command, [(where, r'"worker count=%u sent=%u\n", count, sent')])
    result = subprocess.run(command, cwd=exe.parent, timeout=60, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"pmd_io exit={result.returncode}\n{result.stdout}{result.stderr}")
    lines = [line for line in result.stdout.splitlines() if line.startswith(("driver=", "occupied=", "rx=", "drain="))]
    expected = ["driver=net_ring rx=0/0 tx=1/0 queue_data=present burst=32"]
    for occupied, sent, order in [(0, 3, "ABC"), (2, 1, "XYA"), (3, 0, "XYZ")]:
        expected.extend([f"occupied={occupied} slots={3 - occupied} input=ABC available={1021 - occupied}",
                         f"rx=3 submitted=3 sent={sent} queue_drops={3 - sent} available=1021",
                         f"drain={order} available=1024"])
    if lines != expected:
        raise SystemExit(f"收发记录与预期不一致\n{result.stdout}")
    print(*lines, "verified=3", sep="\n")
    if use_gdb:
        hits = [line for line in result.stdout.splitlines() if line.startswith("worker count=")]
        if hits != [f"worker count=3 sent={n}" for n in (3, 1, 0)]:
            raise SystemExit(f"断点记录与驱动计数不一致\n{result.stdout}{result.stderr}")
        print(*hits, sep="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--gdb", action="store_true", help="在 flush_egress 中直接核对 count 和 sent")
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("需要 Linux 和 DPDK 开发环境")
    cpus = sorted(os.sched_getaffinity(0))
    if len(cpus) < 2:
        parser.error("至少需要两个可用 CPU")
    with TemporaryDirectory(prefix="dppd-pmd-") as directory:
        run(compile_lab(args.build_dir.resolve(), Path(directory)), cpus, args.gdb)
