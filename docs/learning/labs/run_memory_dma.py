"""用同一份项目代码和两个 net_ring 端口核对普通页与大页，不修改主机大页配置"""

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


def compile_lab(build, temp):
    """复用项目的核心静态库和当前 DPDK 的 net_ring 驱动"""
    subprocess.run(["meson", "compile", "-C", build, "-j", "2", "dppd_core"], cwd=ROOT, check=True)
    ring = Path(pkg_config("--variable=libdir")) / "librte_net_ring.so"
    if not ring.is_file():
        raise SystemExit(f"当前 DPDK 缺少 net_ring 开发库 {ring}")
    exe = temp / "memory_dma"
    subprocess.run(["cc", "-std=gnu11", "-g", "-O0", "-Wall", "-Wextra", "-pthread",
                    "-I", ROOT / "include", *shlex.split(pkg_config("--cflags")), LAB / "memory_dma.c",
                    build / "libdppd_core.a", ring, *shlex.split(pkg_config("--libs")), "-o", exe], check=True)
    return exe


def run(exe, cpus, huge_dir=None):
    """每轮启动独立 EAL 进程，只改变内存页配置和实例前缀"""
    mode = "huge" if huge_dir else "normal"
    memory = ["--huge-dir", huge_dir] if huge_dir else ["--no-huge"]
    command = [exe, f"--lcores=0@{cpus[0]},1@{cpus[1]}", "--main-lcore=0", "--no-pci",
               "--no-telemetry", "--iova-mode=va", "-m", "64", f"--file-prefix={exe.parent.name}-{mode}", *memory]
    result = subprocess.run(command, cwd=exe.parent, capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise SystemExit(f"{mode} exit={result.returncode}\n{result.stdout}{result.stderr}")
    lines = [line for line in result.stdout.splitlines()
             if line.startswith(("ports=", "huge=", "mbuf=", "alloc ", "append ", "prepend ",
                                 "bounds ", "tx ", "dequeue ", "free "))]
    if len(lines) != 10:
        raise SystemExit(result.stdout)
    match = re.fullmatch(r"huge=(\d+) segment_page=(\d+) kernel_kb=(\d+) iova=VA", lines[1])
    if not match:
        raise SystemExit(lines[1])
    huge, page, kernel_kb = map(int, match.groups())
    base = os.sysconf("SC_PAGE_SIZE")
    expected_page = page > base if huge_dir else page == base
    if huge != int(bool(huge_dir)) or not expected_page:
        raise SystemExit(f"内存页模式与预期不符 {lines[1]}")
    if kernel_kb and kernel_kb * 1024 != page:
        raise SystemExit(f"内核映射与 DPDK 内存段页大小不一致 {lines[1]}")
    print(f"mode={mode} eal_mb=64", *lines, sep="\n")
    return lines[:1] + lines[2:]


def free_hugepages():
    """系统默认大小的空闲大页数，其他进程也可能改变这个值"""
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith("HugePages_Free:"):
            return int(line.split()[1])
    return None


def run_huge(exe, cpus, mount):
    """只清理本次实验创建的子目录，区分归还 mbuf 和释放大页文件"""
    before = free_hugepages()
    with TemporaryDirectory(prefix="dppd-huge-", dir=mount) as folder:
        private = Path(folder)
        observed = run(exe, cpus, private)
        files = [path for path in private.iterdir() if path.is_file()]
        print(f"hugetlbfs files={len(files)} bytes={sum(path.stat().st_size for path in files)}")
        after_exit = free_hugepages()
    print(f"huge_free before={before} after_exit={after_exit} after_cleanup={free_hugepages()}")
    return observed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--huge-dir", type=Path, help="可选，使用已经挂载且可写的 hugetlbfs 再跑一次")
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("需要 Linux 和 DPDK 开发环境")
    cpus = sorted(os.sched_getaffinity(0))
    if len(cpus) < 2:
        parser.error("需要至少两个可用 CPU")
    with TemporaryDirectory(prefix="dppd-memory-") as directory:
        binary = compile_lab(args.build_dir.resolve(), Path(directory))
        normal = run(binary, cpus)
        if args.huge_dir:
            large = run_huge(binary, cpus, args.huge_dir.resolve())
            if normal != large:
                raise SystemExit("两轮的 mbuf 布局或归还记录不一致")
            print("comparison=matched")
