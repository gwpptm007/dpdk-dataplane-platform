"""Linux 上验证网卡校验失败与软件回退，另行只读盘点真机条件，支持离线复核"""

import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from m3_hardware_peer import pcap
from verify_m3_hardware import verify_packet_evidence


def pkg_config(option):
    return subprocess.check_output(["pkg-config", option, "libdpdk"], text=True).strip()


def compile_lab(build, work):
    """包装函数只计数并调用原函数，控制面和 worker 使用项目编译产物"""
    subprocess.run(["meson", "compile", "-C", build, "-j", "2", "dppd_core"],
                   cwd=ROOT, stdout=sys.stderr, check=True)
    ring = Path(pkg_config("--variable=libdir")) / "librte_net_ring.so"
    exe = work / "nic_proof"
    subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-pthread", "-I", ROOT / "include",
                    *shlex.split(pkg_config("--cflags")), LAB / "nic_proof.c", build / "libdppd_core.a",
                    "-Wl,--wrap=rte_flow_validate", ring, *shlex.split(pkg_config("--libs")), "-o", exe], check=True)
    return exe


def run(exe, name, cpus):
    """两次启动各用一个独立进程，无规则时不查询 COUNT"""
    env = os.environ.copy()
    env.pop("LAB_PREFER", None)
    if name == "prefer":
        env["LAB_PREFER"] = "1"
    cmd = [exe, f"--lcores=0@{cpus[0]},1@{cpus[1]}", "--main-lcore=0", "--no-pci", "--no-huge",
           "--no-telemetry", "-m", "64", f"--file-prefix={exe.parent.name}-{name}"]
    result = subprocess.run(cmd, cwd=exe.parent, env=env, capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise SystemExit(f"{name} exit={result.returncode}\n{result.stdout}{result.stderr}")
    sample = {"name": name}
    for line in result.stdout.splitlines():
        key, sep, value = line.partition("=")
        if sep and key.isidentifier():
            sample[key] = value if key in ("probe_message", "installed", "ids") else int(value)
    return sample


def preflight(build, work):
    """调用项目只读预检，只摘录设备数、结果和阻塞原因，不进入真实收发阶段"""
    destination = work / "preflight"
    cmd = [sys.executable, "-B", ROOT / "scripts/verify_m3_hardware.py", "--build-dir", build,
           "--report-dir", destination]
    run = subprocess.run(cmd, cwd=ROOT, stdout=sys.stderr, timeout=90)
    report = json.loads((destination / "report.json").read_text("utf-8"))
    if run.returncode != 2 or report["in_progress"] or report["status"] != "blocked":
        raise RuntimeError(f"只读预检异常 {report.get('error', report['status'])}")
    scan = json.loads((destination / report["run_id"] / "inventory.json").read_text("utf-8"))["pci_scan"]
    candidates = sum(d["classification"]["kind"] == "physical_candidate" for d in scan["network_devices"])
    return {"exit": run.returncode, "pci_scan": scan["status"], "network_devices": len(scan["network_devices"]),
            "candidates": candidates if scan["status"] == "observed" else None,
            "status": report["status"], "hardware_acceptance": report["hardware_acceptance"],
            "complete_m3_validation": report["complete_m3_validation"], "blockers": report["blockers"]}


def synthetic_checks():
    """用内存生成的 16 帧测试验收函数，每次只动一项，结果与硬件报告分开"""
    frames = [b"A" * 96, b"B" * 128]
    expected = [frame for frame in frames for _ in range(8)]
    before = {"hits": 3, "bytes": 256}
    after = {"hits": 19, "bytes": 2048}
    workers = {"rx_packets": 110, "rx_bytes": 7040, "tx_packets": 10, "tx_bytes": 640}

    def capture(values):
        return pcap([(i + 1, frame) for i, frame in enumerate(values)])

    changed = [b"X" + expected[0][1:], *expected[1:]]
    trials = [
        ("reordered", expected, expected[::-1], after, workers, None),
        ("tx_missing", expected[1:], expected, after, workers, "PCAP"),
        ("rx_same_length", expected, changed, after, workers, "PCAP"),
        ("wrong_bytes", expected, expected, dict(after, bytes=2049), workers, "COUNT"),
        ("worker_tx", expected, expected, after, dict(workers, tx_packets=11), "worker"),
        ("missing_stat", expected, expected, after, {k: v for k, v in workers.items() if k != "rx_bytes"}, "worker"),
    ]
    answers = {}
    for name, sent, received, count, observed, reason in trials:
        try:
            proof = verify_packet_evidence(capture(sent), capture(received), frames, 8, before, count, workers, observed)
        except ValueError as error:
            if not reason or reason not in str(error):
                raise
            answers[name] = "rejected:" + reason
        else:
            if reason or proof != {"packets": 16, "bytes": 1792, "byte_exact": True}:
                raise ValueError(f"验收函数未识别异常 {name}")
            answers[name] = "accepted:16/1792"
    return answers


def verify(report):
    """核对探测、安装与实际包序列，禁止把软件回退或离线样本记为网卡通过"""
    base, prefer = report["cases"]
    if report["driver"] != "net_ring" or (base["name"], prefer["name"]) != ("baseline", "prefer"):
        raise ValueError("实验场景不匹配")
    for row, losses, step in [(base, 0, 1), (prefer, 100, 11)]:
        if not (row["input"] == row["rx"] == 110 and row["tx"] == row["received"] == 110 - losses
                and row["rule_drops"] == row["hits"] == losses and row["bytes"] == losses * 64
                and row["tx_drops"] == 0 and row["available"] == 1024
                and list(map(int, row["ids"].split(","))) == list(range(step, 111, step))):
            raise ValueError(f"包序号、出口、计数或内存池不符 {row['name']}")
    calls = [prefer["calls_after_" + name] for name in ("cache", "require", "prefer")]
    if not (calls == [1, 2, 3] and prefer["require_code"] == prefer["probe_code"] < 0
            and prefer["generation"] == 1 and prefer["installed"] == "software"):
        raise ValueError("校验次数或安装位置不符")
    gate = report["preflight"]
    if not (gate["status"] == "blocked" and gate["exit"] == 2 and gate["hardware_acceptance"] == "not_run"
            and gate["complete_m3_validation"] is False and gate["blockers"]):
        raise ValueError("只读预检不能证明卸载成功")
    if report["synthetic"] != synthetic_checks():
        raise ValueError("离线反例复算不一致")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--check", type=Path, help="只核对现有记录并重跑内存中的反例")
    args = parser.parse_args()
    if args.check:
        verify(json.loads(args.check.read_text("utf-8-sig")))
        print("verified net_ring=2 synthetic=6 hardware=not_run")
    else:
        if sys.platform != "linux" or len(os.sched_getaffinity(0)) < 2:
            parser.error("复跑需要 Linux 和两个可用 CPU")
        cpus = sorted(os.sched_getaffinity(0))
        build = args.build_dir.resolve()
        with TemporaryDirectory(prefix="dppd-proof-") as directory:
            work = Path(directory)
            gate = preflight(build, work)
            binary = compile_lab(build, work)
            results = {"driver": "net_ring", "dpdk": pkg_config("--modversion"),
                       "cases": [run(binary, name, cpus) for name in ("baseline", "prefer")],
                       "preflight": gate, "synthetic": synthetic_checks()}
            verify(results)
            print(json.dumps(results, ensure_ascii=False, indent=2))
