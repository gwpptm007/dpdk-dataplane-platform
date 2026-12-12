"""Windows 双进程实验，运行项目控制层和故障注入库，不启动 dppd、worker 和网卡"""

from difflib import unified_diff
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, SOURCES, link, prepare


def compile_lab(temp):
    prepare(temp)
    # 只补齐 flow_faults.c 用到的类型，创建和删除仍执行集成测试的故障代码
    (temp / "rte_errno.h").write_text("static int rte_errno;\n", encoding="ascii")
    (temp / "rte_flow.h").write_text(
        "struct rte_flow_attr;\nstruct rte_flow_item { int unused; };\n"
        "struct rte_flow_action { int unused; };\n"
        "enum { RTE_FLOW_ERROR_TYPE_UNSPECIFIED };\n"
        "struct rte_flow_error { int type; const char *message; };\n", encoding="ascii")
    gcc = ["gcc", "-std=gnu11", "-O0", "-g", "-pthread", "-I", temp, "-I", ROOT / "include",
           "-include", LAB / "count_compat.h"]
    subprocess.run([*gcc, "-include", LAB / "transfer_compat.h", "-c", ROOT / "lib/control/persistence.c"],
                   cwd=temp, check=True)
    sources = [ROOT / "lib" / (name + ".c") for name in SOURCES]
    sources.extend([temp / "topology.c", temp / "traps.c", LAB / "recovery_replay.c"])
    subprocess.run([*gcc, "-I", ROOT / "tests/integration", "-c", *sources], cwd=temp, check=True)
    return link(temp, gcc, [src.stem + ".o" for src in sources] + ["persistence.o"], "recovery_replay")


def run_case(exe, fault):
    directory = exe.parent / fault
    directory.mkdir()
    env = dict(os.environ, DPPD_TEST_FLOW_FAULT_MODE=fault)
    # 先等故障进程退出，再启动全新的进程，两轮使用同一份 state.bin
    for phase, expected in (("fault", 1), ("replay", 0)):
        yield f"{fault} process={phase}"
        proc = subprocess.run([exe, phase], cwd=directory, env=env, capture_output=True, text=True, timeout=30)
        if proc.returncode != expected or "[dppd-test] live-flows=0" not in proc.stderr:
            raise RuntimeError(f"{fault} {phase} exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
        if (directory / "state.bin").read_bytes() != (directory / "baseline.bin").read_bytes():
            raise RuntimeError(f"{fault} {phase} 的状态文件与初始副本不一致")
        yield from proc.stdout.splitlines()
        yield f"exit={proc.returncode} live=0 snapshot=unchanged"


def check_truncated_copy(exe):
    """单独启动一个进程读取截短的副本，保留两组实验的原文件"""
    directory = exe.parent / "truncated"
    directory.mkdir()
    saved = (exe.parent / "create-rollback" / "state.bin").read_bytes()
    (directory / "state.bin").write_bytes(saved[:-1])
    env = dict(os.environ, DPPD_TEST_FLOW_FAULT_MODE="create-rollback")
    result = subprocess.run([exe, "truncated"], cwd=directory, env=env, capture_output=True, text=True, timeout=30)
    if result.returncode or "[dppd-test] live-flows=0" not in result.stderr:
        raise RuntimeError(f"truncated exit={result.returncode}\n{result.stdout}{result.stderr}")
    return result.stdout.strip()


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW，Linux 可运行 tests/integration/recovery_isolation.py")
    with TemporaryDirectory(prefix="dppd-replay-") as directory:
        binary = compile_lab(Path(directory))
        events = [line for case in ("create-rollback", "delete-restore") for line in run_case(binary, case)]
        events.append(check_truncated_copy(binary))
    print("\n".join(events))
    reference = (LAB / "recovery-replay-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
