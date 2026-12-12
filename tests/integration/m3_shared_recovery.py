#!/usr/bin/env python3
"""验证共享计数器异常退出后的启动检查与重放，驱动对象只存在于测试进程的堆中"""

import argparse
import errno
import hashlib
import json
from pathlib import Path
import re
import signal
import subprocess
import tempfile

from batch_update import check, fields
from health_readiness import clean_environment, daemon_command
from recovery_isolation import stop, wait_for


def check_pending(text, object_id, generation, create_error):
    """核对唯一一次待处理的创建记录，区分计数器自身和引用它的规则"""
    status = fields(text.splitlines()[0])
    check(status["state"] == "external-reconciliation-required" and status["ports"] == "1", text)
    attempts = [fields(line) for line in text.splitlines() if line.startswith("attempt=")]
    check(len(attempts) == 1 and "first-kind=shared-count" in text, text)
    row = attempts[0]
    phase = "created" if create_error == 0 else "create-failed"
    check(row["rule"] == str(object_id) and row["generation"] == str(generation) and row["port"] == "0", text)
    check(row["phase"] == phase and int(row["create-error"]) == create_error, text)
    check("kind=shared-count domain=ingress shared-id=0 shared-generation=0" in text, text)


def run_case(build, destination):
    """正常删除 → 创建同名计数器后异常退出 → 外部确认并重放 → 对照创建失败"""
    report = {"success": False, "scope": "formal_process_with_test_only_indirect", "hardware_acceptance": "not_run"}
    destination.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="dppd-shared-journal-") as temporary:
        directory = Path(temporary)
        (directory / "storage").mkdir()
        sock, state, guard = directory / "ctl.sock", directory / "storage/state.bin", directory / "recovery.bin"
        environment = clean_environment()
        preload = [str(build / "tests/integration/libdppd_shared_recovery_faults.so")]
        # ASan 构建要求运行库先于测试故障库加载，普通构建不额外依赖 sanitizer
        linked = subprocess.check_output(["ldd", str(build / "dppd")], text=True, env=environment)
        sanitizer = re.search(r"\blibasan\.so\S*\s+=>\s+(/\S+)", linked)
        if sanitizer is not None:
            preload.insert(0, sanitizer.group(1))
        daemon_env = dict(environment, LD_PRELOAD=":".join(preload),
                          DPPD_TEST_SHARED_RECOVERY_MODE="normal")
        command = daemon_command(build, directory, 1) + ["--recovery-path", str(guard)]
        daemon = None

        def invoke(arguments, error=None):
            result = subprocess.run(list(map(str, arguments)), env=environment, capture_output=True, text=True, timeout=10)
            check(result.returncode == (0 if error is None else 1), result.stdout + result.stderr)
            if error is not None:
                check(f"({-error})" in result.stderr, result.stderr)
            return result.stdout

        def ctl(*arguments, error=None):
            return invoke([build / "dppctl", "--socket", sock, *arguments], error)

        def tool(*arguments, error=None):
            return invoke([build / "dppd-recovery", *arguments], error)

        def start(name):
            with (destination / name).open("w") as output:
                process = subprocess.Popen(command, env=daemon_env, stdout=output, stderr=subprocess.STDOUT)
            try:
                wait_for(process, sock.exists, "management socket")
                wait_for(process, lambda: fields(ctl("health"))["ready"] == "yes", "worker readiness")
            except Exception:
                stop(process)
                raise AssertionError((destination / name).read_text())
            return process

        def inspect(name):
            text = tool("show", guard)
            (destination / name).write_text(text)
            return fields(text.splitlines()[0]), text

        def blocked_restart(name):
            """旧记录应在配置网口、重放快照和创建管理入口前拦住新进程"""
            before = guard.read_bytes(), state.read_bytes()
            result = subprocess.run(command, env=daemon_env, capture_output=True, text=True, timeout=10)
            log = result.stdout + result.stderr
            (destination / name).write_text(log)
            check(result.returncode != 0 and "requires external reconciliation" in result.stderr, log)
            check("rule snapshot ready:" not in log and "[dppd] port=" not in log and not sock.exists(), log)
            check(before == (guard.read_bytes(), state.read_bytes()), "blocked startup changed durable state")

        try:
            daemon = start("normal.log")
            created = fields(ctl("shared-count-create", 900, 0, "ingress"))
            generation = created["generation"]
            check(generation == "1", str(created))
            count = fields(ctl("shared-count-query", 900, generation))
            check(count["hits"] == "0" and count["bytes"] == "0", str(count))
            deleted = fields(ctl("shared-count-delete", 900, generation))
            check(deleted["revision"] == "2", str(deleted))
            stop(daemon)
            check(daemon.returncode == 0, (destination / "normal.log").read_text())
            status, text = inspect("normal-record.txt")
            check(status["state"] == "clean" and "format=7" in text and "monitor-required=yes" not in text, text)
            old_revision = status["revision"]

            daemon = start("crashed.log")
            generation = fields(ctl("shared-count-create", 900, 0, "ingress"))["generation"]
            check(generation == "3", generation)
            saved = state.read_bytes()
            daemon.kill()
            daemon.wait(timeout=10)
            check(daemon.returncode == -signal.SIGKILL, str(daemon.returncode))
            sock.unlink(missing_ok=True)
            status, text = inspect("crash-record.txt")
            check_pending(text, 900, generation, 0)
            blocked_restart("crash-restart-blocked.log")
            pending = guard.read_bytes()
            plan = invoke([build / "dppd-recovery", "plan", guard, status["revision"]], errno.ENOTSUP)
            (destination / "crash-plan.txt").write_text(plan)
            check("indirect-object-requires-external-cleanup" in plan and "candidates=0" in plan, plan)
            # 测试对象随旧进程的堆释放，真实网卡需另行核实清理结果
            tool("acknowledge-clean", guard, old_revision, "--external-cleanup-complete", error=errno.ESTALE)
            check(guard.read_bytes() == pending and state.read_bytes() == saved, "plan or stale ack changed files")
            tool("acknowledge-clean", guard, status["revision"], "--external-cleanup-complete")
            cleared, clean_text = inspect("acknowledged-record.txt")
            check(cleared["state"] == "clean" and cleared["ports"] == "0" and
                  int(cleared["revision"]) == int(status["revision"]) + 1, clean_text)
            check(fields(clean_text)["attempts"] == "0" and
                  fields(clean_text)["last-attempt"] == fields(text)["last-attempt"], clean_text)
            check(state.read_bytes() == saved, "external acknowledgement changed desired snapshot")
            daemon = start("restored.log")
            current = fields(ctl("shared-count-get", 900, generation))
            check(current["id"] == "900" and current["generation"] == generation and current["install"] == "0"
                  and current["domain"] == "ingress" and current["references"] == "0", str(current))
            page = fields(ctl("shared-count-list").splitlines()[0])
            check(page["total"] == "1" and page["revision"] == "3" and state.read_bytes() == saved, str(page))
            removed = fields(ctl("shared-count-delete", 900, generation))
            check(removed["revision"] == "4", str(removed))
            stop(daemon)
            check(daemon.returncode == 0, (destination / "restored.log").read_text())
            check(inspect("restored-record.txt")[0]["state"] == "clean", "restored exit not clean")

            daemon_env["DPPD_TEST_SHARED_RECOVERY_MODE"] = "create-failed"
            daemon = start("failed-create.log")
            saved = state.read_bytes()
            ctl("shared-count-create", 901, 0, "ingress", error=errno.ENOSPC)
            empty = fields(ctl("shared-count-list").splitlines()[0])
            check(empty["total"] == "0" and empty["revision"] == "4", str(empty))
            check(state.read_bytes() == saved, "failed create changed desired snapshot")
            stop(daemon)
            check(daemon.returncode != 0, "unknown failed create incorrectly acknowledged clean")
            status, text = inspect("failed-create-record.txt")
            check_pending(text, 901, 5, -errno.ENOSPC)
            blocked_restart("failed-create-restart-blocked.log")
            tool("acknowledge-clean", guard, status["revision"], "--external-cleanup-complete")
            report.update(success=True, snapshot_sha256=hashlib.sha256(state.read_bytes()).hexdigest(),
                          cases=["normal_lifecycle", "sigkill_restart_gate", "external_ack_exact_replay",
                                 "unconfirmed_failed_create", "indirect_offline_cleanup_rejection"])
        finally:
            if daemon is not None:
                stop(daemon)
            check(not sock.exists(), "management socket leaked")
            (destination / "report.json").write_text(json.dumps(report, indent=2))
    print("PASS shared COUNT formal process recovery: normal cleanup, SIGKILL gate, exact replay, "
          "failed-create protection and indirect offline rejection; hardware=not_run", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    arguments = parser.parse_args()
    build = arguments.build_dir.resolve()
    run_case(build, build / "m3-shared-recovery")


if __name__ == "__main__":
    main()
