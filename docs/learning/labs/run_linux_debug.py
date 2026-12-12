#!/usr/bin/env python3
"""用 GDB 跟踪 Linux 上的一次旧版本查询，两个进程通过真实管理 socket 通信"""

import argparse
import errno
import os
from pathlib import Path
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/integration"))
from batch_update import check, fields
from health_readiness import clean_environment, daemon_command
from recovery_isolation import stop, wait_for


def location(path, function, anchor):
    """在指定函数内找断点，注释增删后不必手改行号"""
    source = (ROOT / path).read_text(encoding="utf8")
    start = source.index(function)
    pos = source.index(anchor, start, source.index("\n}", start))
    return f"{path}:{source.count(chr(10), 0, pos) + 1}"


def debugger(directory, command, probes, server=False):
    """由 GDB 启动自己的子进程，记录断点后立即继续"""
    script = directory / (Path(command[0]).name + ".gdb")
    with script.open("w", encoding="ascii") as out:
        print("set auto-solib-add off\nset disable-randomization off", file=out)
        if server:
            # 记录 exec 后沿用的 PID，结束时把 SIGTERM 发给 dppd，让它自行清理
            print("""set exec-wrapper /bin/sh -c 'echo $$ > dppd.pid; exec "$@"' sh
handle SIGTERM nostop noprint pass""", file=out)
        for where, message in probes:
            print(f"break {where}\ncommands\nsilent\nprintf {message}\ncontinue\nend", file=out)
        print("run", file=out)
    return ["gdb", "-nx", "-q", "-batch", "--return-child-result", "-x", str(script), "--args", *command]


def run(build, directory):
    (directory / "storage").mkdir()
    env = dict(clean_environment(), DEBUGINFOD_URLS="")
    sock = directory / "ctl.sock"
    daemon = daemon_command(build, directory, 1) + ["--rule-capacity", "4"]
    server = debugger(directory, daemon, [
        (location("lib/control/control.c", "int dppd_control_query_count(", "if (expected_generation !="),
         '"trace server id=%llu expected=%llu current=%llu\\n", rule_id, expected_generation, rule.generation'),
        (location("lib/management/server.c", "int dppd_management_handle(", "response->status = rc;")
         + " if request->operation == DPPD_MANAGEMENT_RULE_COUNT_QUERY",
         '"trace server status=%d\\nrequest_id=%llu\\n", rc, request->request_id'),
    ], server=True)

    def ctl(args, trace=False):
        command = [str(build / "dppctl"), "--socket", str(sock), *args.split()]
        if trace:
            # 服务端 accept 后等待请求的时间有限，两个断点都放在 exchange 外
            command = debugger(directory, command, [
                (location("app/dppctl/main.c", "int main(", "rc = exchange("),
                 '"trace client id=%llu expected=%llu\\nrequest_id=%llu\\n", request.payload.count_query.rule_id, '
                 'request.payload.count_query.expected_generation, request.request_id'),
                (location("app/dppctl/main.c", "int main(", "if (json_output) {"),
                 '"trace client rc=%d status=%d\\nrequest_id=%llu\\n", rc, response.status, response.request_id'),
            ])
        result = subprocess.run(command, cwd=directory, env=env, capture_output=True, text=True, timeout=120)
        check(result.returncode == (1 if trace else 0), result.stdout + result.stderr)
        return result

    log = directory / "dppd.log"
    with log.open("w") as output:
        process = subprocess.Popen(server, cwd=directory, env=env, stdout=output, stderr=subprocess.STDOUT)
    try:
        wait_for(process, sock.exists, "management socket", seconds=120)
        wait_for(process, lambda: fields(ctl("health").stdout)["ready"] == "yes", "ready", seconds=60)
        for old, port in [(0, 9000), (1, 9001)]:
            applied = ctl(f"acl-set 20 0 {old} 100 udp any any any {port} drop count")
            generation = fields(applied.stdout)["generation"]
            check(generation == str(old + 1), applied.stdout)
            print(f"acl-set id=20 port={port} generation={generation}")

        stale = ctl("count 20 1", trace=True)
        current = ctl("rule-status 20").stdout
        info = fields(current)
        check((info["generation"], info["count"]) == ("2", "yes"), current)
        count = ctl("count 20 2").stdout.strip()
        check(count == "count rule=20 generation=2 hits=0 bytes=0", count)
    except Exception:
        print(log.read_text(), file=sys.stderr)
        raise
    finally:
        try:
            pid_file = directory / "dppd.pid"
            if process.poll() is None and pid_file.exists():
                os.kill(int(pid_file.read_text()), signal.SIGTERM)
                process.wait(timeout=60)
        finally:
            stop(process)

    daemon_log = log.read_text()
    check(process.returncode == 0 and not sock.exists(), daemon_log)
    check("available=1024 capacity=1024 in-use=0" in daemon_log, daemon_log)
    server_lines = [line for line in daemon_log.splitlines() if line.startswith("trace server")]
    client_lines = [line for line in stale.stdout.splitlines() if line.startswith("trace client")]
    check(server_lines == ["trace server id=20 expected=1 current=2", f"trace server status={-errno.ESTALE}",
                           "trace server id=20 expected=2 current=2", "trace server status=0"], daemon_log)
    check(client_lines == ["trace client id=20 expected=1", f"trace client rc=0 status={-errno.ESTALE}"],
          stale.stdout + stale.stderr)
    # 两端的输出分别缓冲，先按请求编号核对，再按调用顺序整理记录
    sent, received = [line for line in stale.stdout.splitlines() if line.startswith("request_id=")]
    stale_id, retry_id = [line for line in daemon_log.splitlines() if line.startswith("request_id=")]
    check(sent == stale_id == received and stale_id != retry_id, stale.stdout + daemon_log)
    errors = [line for line in stale.stderr.splitlines() if line.startswith("dppctl:")]
    check(len(errors) == 2 and f"({-errno.ESTALE})" in errors[0] and "rule-status 20" in errors[1], stale.stderr)
    print("request_id matched across client request, server and client response")
    print(client_lines[0], *server_lines[:2], client_lines[1], *errors, sep="\n")
    print(f"count exit={stale.returncode}")
    print(f"rule-status rule={info['rule']} generation={info['generation']} count={info['count']}")
    print(*server_lines[2:], count, sep="\n")
    print("dppd exit=0 socket=removed mbufs=1024/1024")

    # 退出后再连同一路径，验证传输失败不会产生版本提示
    missing = subprocess.run([build / "dppctl", "--socket", sock, "count", "20", "1"],
                             env=env, capture_output=True, text=True, timeout=10)
    check(missing.returncode == 1 and not missing.stdout and len(missing.stderr.splitlines()) == 1
          and missing.stderr.startswith("dppctl: transport failed: ")
          and missing.stderr.strip().endswith(f"({-errno.ENOENT})"), missing)
    print(missing.stderr.strip())
    print(f"after shutdown exit={missing.returncode}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("请在 Linux 上运行真实的 dppd 和 dppctl")
    with TemporaryDirectory(prefix="dppd-debug-") as temp:
        run(args.build_dir.resolve(), Path(temp).resolve())
