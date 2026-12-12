"""Windows 共享计数器恢复实验，复用项目的控制层、恢复文件和集成测试模拟驱动"""

from difflib import unified_diff
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, SOURCES, link, prepare


def compile_lab(temp):
    prepare(temp)
    (temp / "sys").mkdir()
    for name in ("sys/file.h", "sys/random.h"):
        (temp / name).touch()
    # 在 Windows 上只提供计数动作的类型，驱动行为来自 shared_recovery_faults.c
    (temp / "rte_errno.h").write_text("extern int rte_errno;\n#define rte_strerror strerror\n", encoding="ascii")
    (temp / "rte_flow.h").write_text("""
struct rte_flow_error { const char *message; };
struct rte_flow_indir_action_conf { int ingress, egress, transfer; };
struct rte_flow_action_count { unsigned int id; };
struct rte_flow_action { int type; const void *conf; };
struct rte_flow_query_count { int hits_set, bytes_set; uint64_t hits, bytes; };
enum { RTE_FLOW_ACTION_TYPE_COUNT };
struct rte_flow_action_handle *rte_flow_action_handle_create(uint16_t, const struct rte_flow_indir_action_conf *,
    const struct rte_flow_action *, struct rte_flow_error *);
int rte_flow_action_handle_query(uint16_t, const struct rte_flow_action_handle *, void *, struct rte_flow_error *);
int rte_flow_action_handle_destroy(uint16_t, struct rte_flow_action_handle *, struct rte_flow_error *);
""", encoding="ascii")
    # 用项目 shared_count.c 实现这三个接口，其余未使用的驱动入口仍由 traps 拦截
    traps = temp / "traps.c"
    traps.write_text(traps.read_text(encoding="utf8").replace("dppd_flow_shared_count_", "trap_shared_count_"),
                     encoding="utf8")
    gcc = ["gcc", "-std=gnu11", "-O0", "-g", "-pthread", "-I", temp, "-I", ROOT / "include",
           "-I", ROOT / "tests/integration", "-include", LAB / "count_compat.h"]
    for src, compat in (("persistence", "transfer_compat"), ("recovery_guard", "shared_guard_compat")):
        subprocess.run([*gcc, "-include", LAB / (compat + ".h"), "-c", ROOT / "lib/control" / (src + ".c")],
                       cwd=temp, check=True)
    modules = SOURCES + ["control/recovery_plan", "control/tap_content", "offload/shared_count"]
    sources = [ROOT / "lib" / (name + ".c") for name in modules]
    sources.extend([temp / "topology.c", temp / "traps.c", LAB / "shared_recovery.c"])
    subprocess.run([*gcc, "-c", *sources], cwd=temp, check=True)
    objects = [src.stem + ".o" for src in sources] + ["persistence.o", "recovery_guard.o"]
    return link(temp, gcc, objects, "shared_recovery")


def run():
    with TemporaryDirectory(prefix="dppd-shared-") as directory:
        temp = Path(directory)
        exe = compile_lab(temp)
        state, guard = temp / "state.bin", temp / "recovery.bin"

        def invoke(phase, *arguments, expected=0):
            mode = "create-failed" if phase == "fail" else "normal"
            env = dict(os.environ, DPPD_TEST_SHARED_RECOVERY_MODE=mode)
            proc = subprocess.run([exe, phase, *arguments], cwd=temp, env=env, capture_output=True, text=True, timeout=20)
            if proc.returncode != expected:
                raise RuntimeError(f"{phase} exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
            return ["process=" + phase, *proc.stdout.splitlines()]

        def inspect_and_ack():
            # 拒绝重启或确认旧版本都不能修改原件，确认当前版本只允许修改保护文件
            original = state.read_bytes(), guard.read_bytes()
            inspection = invoke("blocked")
            yield from inspection
            if original != (state.read_bytes(), guard.read_bytes()):
                raise RuntimeError("检查残留对象时改写了文件")
            revision = inspection[1].split("revision=")[1]
            yield from invoke("stale", revision)
            if original != (state.read_bytes(), guard.read_bytes()):
                raise RuntimeError("确认旧版本时改写了文件")
            yield from invoke("ack", revision)
            if original[0] != state.read_bytes() or original[1] == guard.read_bytes():
                raise RuntimeError("确认清理后文件变化不符合预期")
            yield "ack state.bin=unchanged recovery.bin=updated"

        yield from invoke("normal")
        yield from invoke("crash", expected=23)
        yield from inspect_and_ack()
        yield from invoke("restore")
        saved = state.read_bytes()
        yield from invoke("fail")
        if state.read_bytes() != saved:
            raise RuntimeError("创建失败后快照被改写")
        yield "failed-create state.bin=unchanged"
        yield from inspect_and_ack()
        yield from invoke("reopen")


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW，Linux 可运行 tests/integration/m3_shared_recovery.py")
    events = list(run())
    print("\n".join(events))
    reference = (LAB / "shared-recovery-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
