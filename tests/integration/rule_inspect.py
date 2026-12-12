#!/usr/bin/env python3
"""用独立 net_ring 实例核对 rule-inspect 的版本、安装位置和普通 COUNT"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import errno
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from batch_update import check, fields
from health_readiness import clean_environment, daemon_command
from recovery_isolation import stop, wait_for


def expected_line(generation):
    """本实验奇数版有 COUNT，偶数版只丢包，始终没有流量进入网口"""
    prefix = f"rule-inspect rule=20 generation={generation} port=0 backend=software count="
    return prefix + ("yes hits=0 bytes=0\n" if generation % 2 else "no\n")


def exercise(build, directory):
    (directory / "storage").mkdir()
    sock = directory / "ctl.sock"
    env = clean_environment()
    cases = []

    def ctl(command, code=0, name=None):
        result = subprocess.run([build / "dppctl", "--socket", sock, *command.split()],
                                cwd=directory, env=env, capture_output=True, text=True, timeout=10)
        check(result.returncode == (1 if code else 0), result)
        if code:
            check(not result.stdout and result.stderr.strip().endswith(f"({-code})"), result)
        else:
            check(not result.stderr, result)
        if name:
            cases.append({"name": name, "command": "dppctl " + command, "exit": result.returncode,
                          "stdout": result.stdout, "stderr": result.stderr})
        return result.stdout

    def replace(old):
        suffix = " count" if old % 2 == 0 else ""
        output = ctl(f"acl-set 20 0 {old} 100 udp any any any 9000 drop{suffix}")
        check(fields(output)["generation"] == str(old + 1), output)

    log = directory / "daemon.log"
    with log.open("w") as output:
        process = subprocess.Popen(daemon_command(build, directory, 1) + ["--rule-capacity", "4"],
                                   cwd=directory, env=env, stdout=output, stderr=subprocess.STDOUT)
    try:
        wait_for(process, sock.exists, "management socket", seconds=60)
        wait_for(process, lambda: fields(ctl("health"))["ready"] == "yes", "ready", seconds=60)
        ctl("rule-inspect 20", errno.ENOENT, "missing")
        replace(0)
        check(ctl("rule-inspect 20 1", name="zero") == expected_line(1), cases)
        check(ctl("rule-inspect 20 any", name="any") == expected_line(1), cases)
        check(ctl("count 20 1") == "count rule=20 generation=1 hits=0 bytes=0\n", "count output changed")
        replace(1)
        ctl("rule-inspect 20 1", errno.ESTALE, "stale")
        check(ctl("rule-inspect 20", name="disabled") == expected_line(2), cases)
        check(ctl("rule-inspect 20 2", name="exact") == expected_line(2), cases)
        ctl("count 20 2", errno.ENODATA, "old-count")
        current = fields(ctl("rule-status 20 2"))
        check((current["generation"], current["backend"], current["count"]) == ("2", "software", "no"), current)

        # 同时发出更新和查询，允许两种先后顺序，但同一行的版本与 COUNT 必须对应
        pairs = 12
        with ThreadPoolExecutor(max_workers=2) as executor:
            for old in range(2, 2 + pairs):
                write = executor.submit(replace, old)
                read = executor.submit(ctl, "rule-inspect 20")
                write.result()
                line = read.result()
                check(line in (expected_line(old), expected_line(old + 1)), line)
        check(ctl("rule-inspect 20") == expected_line(2 + pairs), "final version")
        return {"driver": "net_ring", "cases": cases, "concurrent_pairs": pairs, "final_generation": 2 + pairs}
    except Exception:
        print(log.read_text(), file=sys.stderr)
        raise
    finally:
        stop(process)
        check(process.returncode == 0, log.read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="dppd-inspect-") as tmp:
        print(json.dumps(exercise(args.build_dir.resolve(), Path(tmp).resolve()), indent=2))
