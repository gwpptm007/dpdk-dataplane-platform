"""临时补齐 DPDK 字段声明，运行项目的流规则单测，可选 GDB 观察六次 COUNT 查询"""

import argparse
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[3]
TEST = ROOT / "tests/unit/test_flow_contract.c"
FLOW = ROOT / "lib/offload/rte_flow.c"
RULE = ROOT / "lib/control/rule.c"
MS = ROOT / "tests/unit/meson.build"


def write(temp, name, text):
    path = temp / name
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_text(text, encoding="utf8")
    return path


def prepare(temp):
    # 复用测试自己的函数签名。这里的字段声明只服务于模拟调用，不提供 DPDK ABI
    test = TEST.read_text(encoding="utf8")
    start = test.index("int __wrap_rte_flow_validate(")
    end = test.index(";", test.index("int __wrap_rte_flow_flush(", start))
    declarations = test[start:end + 1].replace("__wrap_", "")
    model = """/** 只模拟单测用到的字段，枚举及布局不能用于真实 DPDK 调用 */
#pragma once
#include <stdint.h>
struct rte_flow;
struct rte_flow_attr { uint32_t group, priority, ingress, egress, transfer, reserved; };
struct rte_flow_item_ipv4 { struct { uint32_t src_addr, dst_addr, next_proto_id, total_length; } hdr; };
struct rte_flow_item_tcp { struct { uint16_t src_port, dst_port; } hdr; };
struct rte_flow_item_udp { struct { uint16_t src_port, dst_port; } hdr; };
struct rte_flow_item_ethdev { uint16_t port_id; };
enum rte_flow_item_type { RTE_FLOW_ITEM_TYPE_END, RTE_FLOW_ITEM_TYPE_ETH, RTE_FLOW_ITEM_TYPE_IPV4,
    RTE_FLOW_ITEM_TYPE_UDP, RTE_FLOW_ITEM_TYPE_TCP, RTE_FLOW_ITEM_TYPE_REPRESENTED_PORT };
struct rte_flow_item { enum rte_flow_item_type type; const void *spec, *last, *mask; };
enum rte_flow_action_type { RTE_FLOW_ACTION_TYPE_END, RTE_FLOW_ACTION_TYPE_DROP, RTE_FLOW_ACTION_TYPE_QUEUE,
    RTE_FLOW_ACTION_TYPE_MARK, RTE_FLOW_ACTION_TYPE_COUNT, RTE_FLOW_ACTION_TYPE_AGE,
    RTE_FLOW_ACTION_TYPE_INDIRECT, RTE_FLOW_ACTION_TYPE_REPRESENTED_PORT };
struct rte_flow_action { enum rte_flow_action_type type; const void *conf; };
struct rte_flow_action_age { uint32_t timeout, reserved; void *context; };
struct rte_flow_action_count { uint32_t id; };
struct rte_flow_action_mark { uint32_t id; };
struct rte_flow_action_queue { uint16_t index; };
struct rte_flow_action_ethdev { uint16_t port_id; };
struct rte_flow_error { const char *message; };
struct rte_flow_query_count { uint32_t reset, hits_set, bytes_set, reserved; uint64_t hits, bytes; };
struct rte_flow_query_age { uint32_t aged, sec_since_last_hit_valid, reserved, sec_since_last_hit; };
"""
    write(temp, "rte_flow.h", model + "\n" + declarations + "\n")
    write(temp, "rte_errno.h", """#pragma once
#include <errno.h>
#include <string.h>
#define rte_errno errno
#define rte_strerror strerror
""")
    write(temp, "rte_version.h", """#pragma once
#define RTE_VERSION_NUM(a,b,c,d) ((a)*0x1000000U + (b)*0x10000U + (c)*0x100U + (d))
#define RTE_VERSION RTE_VERSION_NUM(MODEL_MAJOR,11,0,0)
""")
    write(temp, "rte_ethdev.h", """#pragma once
#include <stdlib.h>
struct rte_eth_dev_info { const char *driver_name; };
static inline int rte_eth_dev_info_get(uint16_t id, struct rte_eth_dev_info *info) { _Exit(78); }
""")
    write(temp, "assert.h", r"""#pragma once
#include <stdio.h>
#include <stdlib.h>
#define assert(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); fflush(stderr); _Exit(77); } } while(0)
""")
    if sys.platform == "win32":
        write(temp, "arpa/inet.h", "#include <winsock2.h>\n")


def run(temp, major):
    # 从 Meson 提取五个链接参数，让项目测试的 __wrap_* 接管对应调用
    build = MS.read_text(encoding="utf8")
    target = build.split("flow_contract_test = executable(", 1)[1].split("])", 1)[0]
    flags = re.findall(r"'(-Wl,--wrap=rte_flow_\w+)'", target)
    if len(flags) != 5:
        raise ValueError(flags)
    exe = temp / f"flow-{major}.exe"
    libs = ["-lws2_32"] if sys.platform == "win32" else []
    cmd = ["gcc", "-std=gnu11", "-Wall", "-g", "-O0", f"-DMODEL_MAJOR={major}",
           "-I", temp, "-I", ROOT / "include", TEST, FLOW, RULE, *flags, *libs, "-o", exe]
    subprocess.run(cmd, check=True, cwd=temp)
    trial = subprocess.run([exe], capture_output=True, timeout=15, cwd=temp)
    message = trial.stderr.decode(errors="replace").strip() or "OK"
    print(f"RTE_VERSION macro={major}.11 exit={trial.returncode} {message}", flush=True)
    trial.check_returncode()
    return exe


def expected_records(temp):
    # MinGW 和 Linux 的 ENODATA 数值不同，从本次编译用的 errno.h 取值
    result = subprocess.run(["gcc", "-E", "-P", "-x", "c", "-"], cwd=temp, text=True,
                            input="#include <errno.h>\nERROR_VALUES ENODATA EIO\n",
                            capture_output=True, check=True)
    values = re.search(r"ERROR_VALUES\s+(\d+)\s+(\d+)", result.stdout)
    if not values:
        raise ValueError("无法读取当前编译器的 ENODATA 和 EIO")
    no_data, io = (-int(value) for value in values.groups())

    # 有效位顺序为 hits_set、bytes_set。失败时调用方的 17 和 29 必须保留
    high = "4294967299/8589934597"
    cases = [
        ("00", 0, high, no_data, 17, 29),
        ("10", 0, high, no_data, 17, 29),
        ("01", 0, high, no_data, 17, 29),
        ("11", 0, high, 0, 4294967299, 8589934597),
        ("11", io, high, io, 17, 29),
        ("11", 0, "0/0", 0, 0, 0),
    ]
    for flags, rc, data, error, hits, size in cases:
        yield "begin reset=0 flags=00 data=0/0"
        yield f"return flags={flags} rc={rc} data={data}"
        yield f"out err={error} hits={hits} bytes={size}"
    yield "total=6 before_invalid=6"


def trace(temp, exe):
    # 单次查询依次观察驱动调用前、驱动返回后、调用方接收结果后三个位置
    test = TEST.read_text(encoding="utf8")
    flow = FLOW.read_text(encoding="utf8")

    def line(source, start, target):
        position = source.index(target, source.index(start))
        return source.count("\n", 0, position) + 1

    before = line(flow, "int dppd_flow_query_count(", "rc = rte_flow_query(")
    after = line(flow, "rc = rte_flow_query(handle->port_id", "if (rc != 0)")
    loop = line(test, "static void counters(", "if (fields == 3)")
    fail = line(test, "static void counters(", "assert(hits == 17 && bytes == 29 &&")
    zero = line(test, "static void counters(", "unsigned int queried = query_calls;")
    last = line(test, "static void counters(", "assert(query_calls == queried);")
    lines = ["set pagination off", "set confirm off"]

    def watch(file, number, expr):
        lines.extend([f"break {file.name}:{number}", "commands", "silent", expr, "continue", "end"])

    watch(FLOW, before, 'printf "FLOW begin reset=%d flags=%d%d data=%llu/%llu\\n", '
          'query.reset,query.hits_set,query.bytes_set,query.hits,query.bytes')
    watch(FLOW, after, 'printf "FLOW return flags=%d%d rc=%d data=%llu/%llu\\n", '
          'query.hits_set,query.bytes_set,rc,query.hits,query.bytes')
    result = 'printf "FLOW out err=%d hits=%llu bytes=%llu\\n", error.code,hits,bytes'
    for point in (loop, fail, zero):
        watch(TEST, point, result)
    watch(TEST, last, 'printf "FLOW total=%u before_invalid=%u\\n",query_calls,queried')
    script = write(temp, "trace.gdb", "\n".join(lines + ["run"]) + "\n")
    p = subprocess.run(["gdb", "-nx", "-batch", "-x", script, exe], capture_output=True,
                       cwd=temp, check=True, timeout=30)
    records = [r[5:] for r in p.stdout.decode(errors="replace").splitlines() if r.startswith("FLOW ")]
    print("\n".join(records))
    if records != list(expected_records(temp)):
        raise RuntimeError(f"GDB 的六次计数查询与预期不符 {p.stderr!r}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gdb", action="store_true", help="核对 22.11 宏分支中的六次 COUNT 查询")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dppd-flow-") as directory:
        temp = Path(directory)
        prepare(temp)
        run(temp, 21)
        exe = run(temp, 22)
        if args.gdb:
            trace(temp, exe)
