"""用固定管理响应运行 dppctl，核对普通文本、JSON 和退出码"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, prepare

CLI = ROOT / "app/dppctl"


def build(temp, source):
    prepare(temp)
    (temp / "sys").mkdir()
    for header in ("socket.h", "un.h"):
        (temp / "sys" / header).touch()
    shutil.copyfile(source, temp / "main.c")
    exe = temp / "dppctl.exe"
    # MinGW 缺少 Linux 文件标志和 getline，本组命令不读取配置文件
    gcc = ["gcc", "-std=gnu11", "-g", "-O0", "-I", temp, "-I", ROOT / "include", "-I", CLI,
           "-include", LAB / "count_compat.h", "-include", "ws2tcpip.h",
           "-DWIN32_LEAN_AND_MEAN", "-Dgetline(...)=(_Exit(78), -1)",
           "-DO_CLOEXEC=0", "-DO_NOFOLLOW=0", "-DO_NONBLOCK=0"]
    subprocess.run([*gcc, LAB / "count_error.c", CLI / "json.c", *sorted(CLI.glob("*_cli.c")),
                    "-Wl,--stack,33554432", "-lws2_32", "-o", exe], check=True, cwd=temp)
    return exe


def run(exe, scenario, command):
    env = dict(os.environ, DPPD_LAB_RESPONSE=scenario)
    process = subprocess.run([exe, *command.split()], env=env, cwd=exe.parent, timeout=10,
                             capture_output=True, text=True)
    return {"command": "dppctl " + command, "exit": process.returncode,
            "stdout": process.stdout, "stderr": process.stderr}


def cases():
    # 模拟响应与命令独立，any 收到 -ESTALE 是刻意注入的边界测试
    yield "stale", "stale", "count 20 1"
    yield "socket", "stale", "--socket /tmp/other.sock count 20 1"
    yield "wide", "stale", "count 18446744073709551615 18446744073709551614"
    yield "version-zero", "stale", "count 20 0"
    yield "json-stale", "stale", "--json count 20 1"
    yield "missing", "missing", "count 99 2"
    yield "transport", "transport", "count 20 1"
    yield "any-stale", "stale", "count 20 any"
    yield "age", "stale", "rule-age 20 1"
    yield "delete", "stale", "delete 20 1"
    yield "status", "status", "rule-status 20"
    yield "zero", "zero", "count 20 2"
    yield "hits", "hits", "count 20 any"
    yield "json-hits", "hits", "--json count 20 2"


def verify(results, baseline=None):
    # strerror 由当前 C 运行库提供，用相同错误的 rule-age 对照原始首行
    stale = results["age"]["stderr"]
    if not re.fullmatch(r"dppctl: request failed: [^\n]+ \(-116\)\n", stale):
        raise AssertionError(stale)
    for name, record in results.items():
        stdout, stderr = "", ""
        if name in ("stale", "socket", "wide", "version-zero"):
            rule_id, version = record["command"].split()[-2:]
            suffix = " (use the same --socket path)" if name == "socket" else ""
            stderr = (stale + f"dppctl: count rule_id={rule_id} expected_generation={version} does not match. "
                      f"Check the current generation with 'dppctl rule-status {rule_id}'{suffix}\n")
        elif name in ("any-stale", "age", "delete"):
            stderr = stale
        elif name in ("transport", "missing"):
            kind = "transport" if name == "transport" else "request"
            stderr = record["stderr"]
            if not re.fullmatch(rf"dppctl: {kind} failed: [^\n]+ \(-2\)\n", stderr):
                raise AssertionError(record)
        elif name == "json-stale":
            stdout = '{"api_version":"v1","status":-116,"data":{}}\n'
        elif name == "json-hits":
            stdout = ('{"api_version":"v1","status":0,"data":'
                      '{"id":"20","generation":"2","hits":"1","bytes":"64"}}\n')
        elif name == "status":
            stdout = ("rule-status rule=20 generation=2 port=0 backend=software fallback=software-only "
                      "count=yes install-scope=rule commit-rules=1 install-ns=unknown persistence=disabled "
                      "dirty=no persisted-generation=0 repository-generation=2 last-error=0\n")
        elif name in ("zero", "hits"):
            totals = "hits=0 bytes=0" if name == "zero" else "hits=1 bytes=64"
            stdout = f"count rule=20 generation=2 {totals}\n"
        else:
            raise AssertionError(name)

        code = 0 if name in ("hits", "zero", "status", "json-hits") else 1
        if (record["exit"], record["stdout"], record["stderr"]) != (code, stdout, stderr):
            raise AssertionError(f"{name} expected {(code, stdout, stderr)!r} got {record!r}")
        if baseline is not None:
            old = dict(record, stderr=stderr.split("\n", 1)[0] + "\n" if stderr else "")
            if old != baseline[name]:
                raise AssertionError(f"{name} before {baseline[name]!r} after {record!r}")


def verify_breakpoints(exe):
    """在客户端收到响应和进入提示分支时取值，断点跟随当前源码行号"""
    lines = [line.strip() for line in (exe.parent / "main.c").read_text(encoding="utf8").splitlines()]
    received = lines.index("if (json_output) {") + 1
    hint = lines.index("uint64_t id = request.payload.count_query.rule_id;") + 1
    script = exe.parent / "count.gdb"
    script.write_text(f"""set confirm off
break main.c:{received}
commands
silent
printf "trace rc=%d status=%d json=%d id=%llu expected=%llu\\n", rc, response.status, json_output, request.payload.count_query.rule_id, request.payload.count_query.expected_generation
continue
end
break main.c:{hint}
commands
silent
printf "trace hint\\n"
continue
end
set environment DPPD_LAB_RESPONSE stale
run count 20 1
run --json count 20 1
run count 20 any
set environment DPPD_LAB_RESPONSE zero
run count 20 2
""", encoding="ascii")
    proc = subprocess.run(["gdb", "-nx", "-batch", "-x", script, exe], cwd=exe.parent,
                          capture_output=True, text=True, timeout=60)
    trace = [line for line in proc.stdout.splitlines() if line.startswith("trace ")]
    if proc.returncode or trace != [
        "trace rc=0 status=-116 json=0 id=20 expected=1",
        "trace hint",
        "trace rc=0 status=-116 json=1 id=20 expected=1",
        "trace rc=0 status=-116 json=0 id=20 expected=18446744073709551615",
        "trace rc=0 status=0 json=0 id=20 expected=2",
    ]:
        raise RuntimeError(proc.stdout + proc.stderr)
    print(*trace, sep="\n", file=sys.stderr)


def collect(source, debug=False):
    with TemporaryDirectory(prefix="dppctl-count-") as directory:
        exe = build(Path(directory), source)
        if debug:
            verify_breakpoints(exe)
        return {name: run(exe, scenario, command) for name, scenario, command in cases()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, help="额外编译修改前的 main.c，对照每条命令")
    parser.add_argument("--gdb", action="store_true", help="核对四次响应和唯一一次提示")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("本实验使用 Windows MinGW 复现客户端输出")
    before = collect(args.baseline) if args.baseline else None
    after = collect(CLI / "main.c", args.gdb)
    verify(after, before)
    for name, record in after.items():
        print(json.dumps({"case": name, **record}, separators=(",", ":")))
