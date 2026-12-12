"""在 Windows 上复跑 UDP 规则的安装、软件匹配、模拟驱动查询、更新和删除"""

from argparse import ArgumentParser
from collections import Counter
from difflib import unified_diff
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, SOURCES, link, prepare
from udp_cli import compile_cli


def compile_lab(temp):
    prepare(temp)
    gcc = ["gcc", "-std=gnu11", "-g", "-O0", "-pthread", "-I", temp, "-I", ROOT / "include",
           "-include", LAB / "count_compat.h"]
    objects = compile_cli(temp, gcc)
    subprocess.run([*gcc, "-include", LAB / "transfer_compat.h", "-c", ROOT / "lib/control/persistence.c"],
                   cwd=temp, check=True)
    modules = [*SOURCES, "dataplane/packet", "dataplane/ipv6", "dataplane/tunnel"]
    sources = [ROOT / "lib" / (name + ".c") for name in modules]
    sources.extend([temp / "topology.c", temp / "traps.c", LAB / "udp_path.c"])
    subprocess.run([*gcc, "-c", *sources], cwd=temp, check=True)
    objects.extend(src.stem + ".o" for src in sources)
    return link(temp, gcc, [*objects, "persistence.o"], "udp_path")


def verify_calls(temp, exe):
    """统计三个独立场景的实际调用，单独检查关闭网卡选项后的重新规划"""
    probes = {
        "dppd_control_apply": 6,
        "dppd_plan_rule if context->hardware_available": 6,
        "dppd_plan_rule if !context->hardware_available": 2,
        "dppd_packet_parse_buffer": 8,
        "dppd_software_backend_decide_counted": 8,
        "dppd_rte_flow_backend_query_count": 3,
        "dppd_control_rule_status": 3,
        "dppd_control_remove": 3,
    }
    commands = temp / "udp.gdb"
    with commands.open("w", encoding="ascii") as script:
        for probe in probes:
            print(f'break {probe}\ncommands\nsilent\nprintf "visit {probe}\\n"\ncontinue\nend', file=script)
        print("run\nquit $_exitcode", file=script)
    proc = subprocess.run(["gdb", "-nx", "-batch", "-x", commands, exe],
                          cwd=temp, capture_output=True, text=True, timeout=60)
    calls = Counter(line[6:] for line in proc.stdout.splitlines() if line.startswith("visit "))
    if proc.returncode or calls != probes:
        raise RuntimeError(f"GDB exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
    return [f"{probe} = {calls[probe]}" for probe in probes]


def run(debug=False):
    with TemporaryDirectory(prefix="dppd-udp-path-") as directory:
        temp = Path(directory)
        exe = compile_lab(temp)
        proc = subprocess.run([exe], cwd=temp, capture_output=True, text=True, timeout=30)
        if proc.returncode:
            raise RuntimeError(f"exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
        return proc.stdout.splitlines(), verify_calls(temp, exe) if debug else []


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW")
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--gdb", action="store_true", help="用 GDB 断点核对各路径的调用次数")
    events, calls = run(parser.parse_args().gdb)
    print("\n".join(events))
    reference = (LAB / "udp-path-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
    if calls:
        print("\n".join(calls))
