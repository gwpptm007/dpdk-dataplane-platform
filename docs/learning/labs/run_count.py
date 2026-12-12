"""在临时目录交叉运行两种测试与两种 COUNT 实现，可用 --gdb 核对第一次满表提交。"""

import argparse
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parents[2]
TEST = ROOT / "tests/unit/test_software_count_batch.c"
SOURCE = ROOT / "lib/dataplane/software_backend.c"
DEPENDENCIES = [
    "dataplane/software_shared", "dataplane/acl", "dataplane/exact", "control/transaction",
    "control/rule", "control/flow_shared_count", "control/admission", "observability/rule_latency",
]
CHECK = "assert(batch.count == capacity);"


def unique(text, anchor):
    if text.count(anchor) != 1:
        raise ValueError(f"找不到唯一的源码位置，已停止实验 {anchor!r}")
    return text.index(anchor)


def variants(temp):
    test = TEST.read_text(encoding="utf8")
    call = "    test_full_batch();"
    unique(test, call)
    baseline = temp / "baseline.c"
    baseline.write_text(test.replace(call, "    if (0) test_full_batch();"), encoding="utf8")

    # 只在副本中移动满表判断，保留查找和合并算法
    source = SOURCE.read_text(encoding="utf8")
    flush = ("    if (batch->count == DPPD_SOFTWARE_COUNT_BATCH_SIZE)\n"
             "        dppd_software_count_batch_flush(batch);\n")
    lookup = source.index("    for (uint16_t i = 0; i < batch->count; ++i)", unique(source, "static void count_packet("))
    if not lookup < source.index("if (batch->entries[i].metrics == metrics)", lookup) < unique(source, flush):
        raise ValueError("count_packet 的控制流已变化")
    early = temp / "early.c"
    early.write_text(source[:lookup] + flush + source[lookup:].replace(flush, ""), encoding="utf8")

    repeat = unique(test, "count_drop(&backend, &batch, 0, 96);")
    line = test.count("\n", 0, test.index(CHECK, repeat)) + 1
    return baseline, early, line


def prepare(temp):
    # 兼容头只对这次编译生效，断言失败输出行号和表达式，避免 Windows 弹窗
    (temp / "rte_common.h").touch()
    (temp / "rte_rcu_qsbr.h").touch()
    (temp / "assert.h").write_text(
        '#include <stdio.h>\n#define assert(x) do { if (!(x)) { '
        'fprintf(stderr, "line %d: %s\\n", __LINE__, #x); fflush(stderr); _Exit(77); } } while (0)\n',
        encoding="ascii",
    )
    libs = []
    if sys.platform == "win32":
        (temp / "arpa").mkdir()
        (temp / "arpa/inet.h").write_text("#include <winsock2.h>\n", encoding="ascii")
        libs.append("-lws2_32")
    cc = ["gcc", "-std=gnu11", "-g", "-O0", "-Wall", "-pthread", "-ffunction-sections", "-fdata-sections",
          "-I", temp, "-I", ROOT / "include", "-include", LAB / "count_compat.h"]
    common = [ROOT / "lib" / (name + ".c") for name in DEPENDENCIES]
    subprocess.run([*cc, "-c", *common], cwd=temp, check=True)
    return cc, [*(temp / (p.stem + ".o") for p in common), "-Wl,--gc-sections", *libs]


def trace(exe, line, faulty):
    # 第 33 包返回后读取规则 1，再从首次满表提交的调用者读取触发包长
    commands = exe.with_suffix(".gdb")
    commands.write_text(f"""set pagination off
break {TEST.name}:{line}
commands
silent
set $first = batch.entries[0]
printf "repeat slots=%u local=%llu/%llu published=%llu/%llu\\n", batch.count,$first.hits,$first.bytes,$first.metrics->hits,$first.metrics->bytes
continue
end
break dppd_software_count_batch_flush if batch->count == sizeof(batch->entries)/sizeof(batch->entries[0])
commands
silent
up-silently
printf "flush bytes=%u\\n", bytes
disable 2
continue
end
run
""", encoding="ascii")
    result = subprocess.run(["gdb", "-nx", "-batch", "-x", commands, exe], cwd=exe.parent,
                            capture_output=True, timeout=45, check=True)
    rows = [s for s in result.stdout.decode(errors="replace").splitlines() if s.startswith(("repeat ", "flush "))]
    expected = (["flush bytes=96", "repeat slots=1 local=1/96 published=1/64"] if faulty else
                ["repeat slots=32 local=2/160 published=0/0", "flush bytes=128"])
    if rows != expected:
        raise RuntimeError(f"GDB 现场与预期不符 {result.stdout!r} {result.stderr!r}")
    for row in rows:
        print("  gdb", row)


def run(temp, use_gdb):
    baseline, early, line = variants(temp)
    cc, link = prepare(temp)
    for test in [baseline, TEST]:
        for impl in [SOURCE, early]:
            label = ("baseline" if test == baseline else "boundary") + ("-early" if impl == early else "-current")
            exe = temp / (label + ".exe")
            subprocess.run([*cc, test, impl, *link, "-o", exe], cwd=temp, check=True)
            result = subprocess.run([exe], cwd=temp, capture_output=True, timeout=30)
            error = result.stderr.decode(errors="replace").strip()
            expected = (77, f"line {line}: batch.count == capacity") if test == TEST and impl == early else (0, "")
            print(label, f"exit={result.returncode}", error or "OK", flush=True)
            if (result.returncode, error) != expected:
                raise RuntimeError(f"{label} 未命中预期结果 {expected!r}")
            if use_gdb and test == TEST:
                trace(exe, line, impl == early)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gdb", action="store_true", help="用 GDB 复核满表时的事件顺序与计数")
    with TemporaryDirectory(prefix="dppd-count-") as directory:
        run(Path(directory), parser.parse_args().gdb)
