"""在 Windows 临时目录运行项目 transfer 单测，使用单测原有的模拟驱动"""

import argparse
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[3]
LAB = ROOT / "docs/learning/labs"
TEST = ROOT / "tests/unit/test_transfer.c"
SOURCES = """
    control/transfer control/control control/reset control/rule_repository control/slot_index
    control/planner control/transaction control/rule control/admission control/flow_shared_count
    offload/capability offload/rte_flow_backend dataplane/software_backend dataplane/software_shared
    dataplane/acl dataplane/exact observability/rule_latency observability/rule_observation
""".split()


def prepare(temp):
    (temp / "arpa").mkdir()
    (temp / "arpa/inet.h").write_text("#include <winsock2.h>\n", encoding="ascii")
    (temp / "rte_common.h").touch()
    (temp / "rte_rcu_qsbr.h").touch()
    (temp / "assert.h").write_text(
        '#pragma once\n#include <stdio.h>\n#define assert(x) do { if (!(x)) { '
        'fprintf(stderr, "%s:%d %s\\n", __FILE__, __LINE__, #x); fflush(stderr); _Exit(77); } } while (0)\n',
        encoding="ascii",
    )

    # 使用项目的角色解析和端口查找代码，跳过本用例不需要的 Linux 设备发现
    text = (ROOT / "lib/device/topology.c").read_text(encoding="utf8")
    roles = text[text.index("static void clear_role("):text.index("static int copy_attribute(")]
    find = text[text.index("const struct dppd_endpoint *dppd_topology_find("):text.index("void dppd_topology_dump(")]
    (temp / "topology.c").write_text('#include "dppd/topology.h"\n#include <limits.h>\n#include <string.h>\n'
                                     + roles + find, encoding="utf8")

    # 链接所需但本用例不应访问的默认驱动和路由接口，一旦调用就终止实验
    traps = ['#include "dppd/control.h"\n#include <stdio.h>']
    for header in ("offload.h", "routing.h"):
        text = (ROOT / "include/dppd" / header).read_text(encoding="utf8")
        for decl in re.findall(r"^(?:int|void) dppd_(?:flow_\w+|routing_close|routing_status)\([^;]+\);", text, re.M):
            traps.append(decl[:-1] + ' { fprintf(stderr, "unexpected call %s\\n", __func__); _Exit(78); }')
    (temp / "traps.c").write_text("\n".join(traps) + "\n", encoding="utf8")


def build(temp, gcc):
    windows = gcc + ["-include", LAB / "transfer_compat.h", "-c"]
    subprocess.run([*windows, "-DTEST_TRANSFER", TEST], cwd=temp, check=True)
    subprocess.run([*windows, ROOT / "lib/control/persistence.c"], cwd=temp, check=True)
    sources = [ROOT / "lib" / (name + ".c") for name in SOURCES]
    subprocess.run([*gcc, "-c", *sources, "topology.c", "traps.c"], cwd=temp, check=True)
    return [p.stem + ".o" for p in sources] + ["topology.o", "traps.o", "test_transfer.o", "persistence.o"]


def link(temp, gcc, objects, name):
    exe = temp / (name + ".exe")
    subprocess.run([*gcc, *objects, "-Wl,--stack,33554432", "-lws2_32", "-o", exe], cwd=temp, check=True)
    return exe


def verify_guards(temp, gcc, objects):
    # 每个副本只改一个判断或参数，必须在预期断言失败，其他失败不能算通过
    cases = [
        ("skip-version", "control/control", "int dppd_control_query_count(",
         "if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != rule.generation)",
         "if (0)", "dppd_control_query_count(&control, spec.first_rule_id, graph.repository_generation, &stale) == -ESTALE"),
        ("first-handle", "offload/rte_flow_backend", "int dppd_rte_flow_backend_query_count(",
         "return backend->api.query_count(handle, hits, bytes, error);",
         "return backend->api.query_count(&backend->objects[0].handle, hits, bytes, error);",
         "fake.last_query_flow == handles[i].flow"),
    ]
    for name, module, function, old, new, assertion in cases:
        src = ROOT / "lib" / (module + ".c")
        text = src.read_text(encoding="utf8")
        start = text.index(function)
        end = text.index("\n}", start)
        if text.count(old, start, end) != 1:
            raise ValueError(f"{function} 的代码已变化，请核对实验位置")
        variant = temp / (name + ".c")
        variant.write_text(text[:start] + text[start:end].replace(old, new) + text[end:], encoding="utf8")
        subprocess.run([*gcc, "-I", src.parent, "-c", variant], cwd=temp, check=True)
        files = [name + ".o" if obj == src.stem + ".o" else obj for obj in objects]
        exe = link(temp, gcc, files, name)
        trial = subprocess.run([exe], cwd=temp, capture_output=True, timeout=30)
        error = trial.stderr.decode(errors="replace").strip()
        if trial.returncode != 77 or not error.endswith(" " + assertion):
            raise RuntimeError(f"{name} 未命中预期断言，退出码 {trial.returncode} {error}")
        print(f"{name} exit=77 caught {assertion}")


def trace(temp, exe):
    source = TEST.read_text(encoding="utf8")
    start = source.index("static void generic_unknown_pair(")
    stop = source.index("\n}", start)
    script = ["set pagination off", "set confirm off", "set print thread-events off"]

    def watch(statement, fmt, *args):
        pos = source.index(statement, start, stop)
        line = source.count("\n", 0, pos) + 1
        fields = ",".join(["bidirectional", *args])
        script.extend([f"break {TEST.name}:{line}", "commands", "silent",
                       f'printf "TRACE bidir=%u {fmt}\\n", {fields}', "continue", "end"])

    plan = "edges=%u generation=%llu validated=%u created=%u"
    values = ["graph.count", "graph.repository_generation", "fake.validations", "fake.creates"]
    watch("assert(fake.validations == 0", "plan " + plan, *values)
    watch("check_graph(&graph, &spec)", "apply " + plan, *values)
    watch("assert(fake.queries == 0)", "stale id=%llu requested=%llu actual=%llu queries=%u",
          "spec.first_rule_id", "graph.repository_generation", "results[0].generation", "fake.queries")
    watch("assert(observed.rule_id ==", "count id=%llu revision=%llu install=%u src=%u dst=%u flow=%llu hits=%llu bytes=%llu",
          "observed.rule_id", "observed.generation", "handles[i].port_id", "installed[i].matches[0].spec.ethdev_port_id",
          "installed[i].actions[1].conf.ethdev_port_id", "(unsigned long long)fake.last_query_flow", "observed.hits", "observed.bytes")
    watch("fake.fail_validate_at =", "bad-input validated=%u created=%u removed=%u queries=%u",
          "fake.validations", "fake.creates", "fake.removes", "fake.queries")
    watch("assert(fake.validations == count + 1U", "bad-driver validated=%u created=%u removed=%u generation=%llu dirty=%u",
          "fake.validations", "fake.creates", "fake.removes", "control.rules.generation", "control.persistence_dirty")
    watch("dppd_persisted_snapshot_destroy(&snapshot)", "readback records=%u generation=%llu",
          "snapshot.count", "snapshot.repository_generation")
    watch("assert(unlink(path)", "fini removed=%u", "fake.removes")
    commands = temp / "trace.gdb"
    commands.write_text("\n".join(script + ["run"]) + "\n", encoding="ascii")
    result = subprocess.run(["gdb", "-nx", "-batch", "-x", commands, exe], cwd=temp,
                            check=True, capture_output=True, timeout=45)
    lines = [s[6:] for s in result.stdout.decode(errors="replace").splitlines() if s.startswith("TRACE ")]
    print("\n".join(lines))
    if lines != list(expected()):
        raise RuntimeError(f"断点记录不符合本用例预期 {result.stderr!r}")


def expected():
    for bidir in (0, 1):
        n = bidir + 1
        prefix = f"bidir={bidir} "
        yield prefix + f"plan edges={n} generation=0 validated=0 created=0"
        yield prefix + f"apply edges={n} generation={n} validated={n} created={n}"
        if bidir:
            yield prefix + "stale id=100 requested=2 actual=1 queries=0"
        for index, (src, dst) in enumerate([(16, 12), (12, 16)][:n]):
            yield (prefix + f"count id={100 + index} revision={index + 1} install=10 src={src} dst={dst} "
                   f"flow={index + 1} hits=4294967299 bytes=8589934599")
        yield prefix + f"bad-input validated={n} created={n} removed=0 queries={n}"
        yield prefix + f"bad-driver validated={n + 1} created={n} removed=0 generation={n} dirty=0"
        yield prefix + f"readback records={n} generation={n}"
        yield prefix + f"fini removed={n}"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gdb", action="store_true", help="核对单向和双向测试的断点记录")
    parser.add_argument("--guards", action="store_true", help="用两个临时错误副本复核版本与句柄断言")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("本实验适用于 Windows MinGW，Linux 可直接运行项目的 test_transfer")
    with TemporaryDirectory(prefix="dppd-transfer-") as directory:
        temp = Path(directory)
        prepare(temp)
        gcc = ["gcc", "-std=gnu11", "-g", "-O0", "-pthread", "-I", temp, "-I", ROOT / "include",
               "-include", LAB / "count_compat.h"]
        objects = build(temp, gcc)
        binary = link(temp, gcc, objects, "transfer")
        subprocess.run([binary], cwd=temp, check=True, timeout=30)
        if args.gdb:
            trace(temp, binary)
        if args.guards:
            verify_guards(temp, gcc, objects)
