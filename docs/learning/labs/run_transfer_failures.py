"""用 MinGW 和 GDB 对照 transfer 的三种失败路径，按事件顺序核对参考记录"""

from difflib import unified_diff
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, TEST, build, link, prepare


def location(path, function, statement):
    """只在指定函数内找断点，避免源码注释增减后行号失效"""
    text = path.read_text(encoding="utf8")
    start = text.index("\n" + function + "(")
    end = text.index("\n}", start)
    if text.count(statement, start, end) != 1:
        raise ValueError(f"{function} 内找不到唯一的 {statement}")
    line = text.count("\n", 0, text.index(statement, start, end)) + 1
    return f"{path.name}:{line}"


def commands():
    script = ["set pagination off", "set confirm off", "set print thread-events off", "set $m = -1"]

    def watch(where, *body):
        script.extend([f"break {where}", "commands", "silent", *body, "continue", "end"])

    def event(where, fmt, *fields):
        args = ", ".join(["$m", *fields])
        watch(where + " if $m >= 0", f'printf "TRACE mode=%u {fmt}\\n", {args}')

    # 用本次构建的 errno 和状态枚举解释数值，避免假设 Windows 与 Linux 的错误码相同
    errors = ("ENOTSUP", "ENOSPC", "EBUSY", "EUCLEAN", "EALREADY")
    states = ("READY", "RECONCILIATION_REQUIRED", "RESTART_REQUIRED")
    watch("test_transfer.c:main",
          *(f'printf "NAME -%d -{name}\\n", {name}' for name in errors),
          *(f'printf "NAME %d {name}\\n", DPPD_CONTROL_RECOVERY_{name}' for name in states))

    # 只记录 failures 三轮测试，其他用例照常执行断言
    watch(location(TEST, "static void failures", "reset_fake();"), "set $m = mode")
    watch(location(TEST, "static void failures", "assert(dppd_control_fini(&control) == 0);"), "set $m = -1")
    event("fake_validate", "validate id=%llu", "rule->id")
    event("fake_create", "create id=%llu", "rule->id")
    event("rte_flow_backend.c:transaction_rollback", "rollback id=%llu installed=%u has_flow=%u",
          "item->rule.id", "((struct dppd_rte_flow_object *)token)->installed",
          "((struct dppd_rte_flow_object *)token)->handle.flow != 0")
    event("fake_remove", "remove id=%llu attempt=%u", "handle->rule_id", "fake.removes + 1")
    event("control.c:observe_transaction", "transaction failed_id=%llu error=%d rollback_error=%d",
          "transaction->items[transaction->failure_item].rule.id",
          "transaction->failure_code", "transaction->rollback_code")

    # 规划成功时检查返回图，安装失败时从 fail 回到调用者读取本次请求 ID
    plan = location(ROOT / "lib/control/transfer.c", "int dppd_control_transfer", "return 0;")
    event(plan, "plan first_id=%llu edges=%u generation=%llu state=%d",
          "spec->first_rule_id", "graph->count", "graph->repository_generation", "control->recovery_state")
    watch("transfer.c:fail if $m >= 0 && rc != 0", "set $err = rc", "up-silently",
          'printf "TRACE mode=%u transfer first_id=%llu rc=%d validated=%u created=%u removed=%u\\n", '
          '$m, spec->first_rule_id, $err, fake.validations, fake.creates, fake.removes')
    status = location(ROOT / "lib/control/control.c", "void dppd_control_recovery_status", "status->last_error =")
    event(status, "status state=%d residual=%u last_error=%d records=%u generation=%llu",
          "status->state", "status->residual_objects", "service->recovery_last_error",
          "service->rules.count", "service->rules.generation")
    retry = location(ROOT / "lib/control/control.c", "int dppd_control_reconciliation_retry", "return finish_observed(")
    event(retry, "retry rc=%d removed=%u", "rc", "fake.removes")
    return "\n".join(script + ["run"]) + "\n"


def run(temp):
    prepare(temp)
    gcc = ["gcc", "-std=gnu11", "-g3", "-O0", "-pthread", "-I", temp, "-I", ROOT / "include",
           "-include", LAB / "count_compat.h"]
    exe = link(temp, gcc, build(temp, gcc), "transfer")
    script = temp / "failures.gdb"
    script.write_text(commands(), encoding="ascii")
    result = subprocess.run(["gdb", "-nx", "-batch", "-return-child-result", "-x", script, exe],
                            cwd=temp, capture_output=True, timeout=60)
    output = result.stdout.decode(errors="replace")
    if result.returncode or "PASS transfer" not in output:
        raise RuntimeError(output + result.stderr.decode(errors="replace"))

    names = dict(re.findall(r"^NAME (-?\d+) (\S+)", output, re.M))
    for line in output.splitlines():
        if line.startswith("TRACE "):
            line = re.sub(r"(?<=state=)\d+", lambda m: names[m[0]], line[6:])
            yield re.sub(r"(?<==)-\d+", lambda m: names.get(m[0], m[0]), line)


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW 和 GDB")
    with TemporaryDirectory(prefix="dppd-rollback-") as directory:
        events = list(run(Path(directory)))
    print("\n".join(events))
    expected = (LAB / "transfer-failures-results.txt").read_text(encoding="utf8").splitlines()
    if events != expected:
        sys.exit("\n".join(unified_diff(expected, events, "expected", "actual", lineterm="")))
