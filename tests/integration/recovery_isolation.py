#!/usr/bin/env python3
"""Test daemon isolation/retry/restart using an explicit flow API fault fixture."""

import argparse
import errno
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time

from batch_update import check, fields
from telemetry_client import (Telemetry, check_latency_commits, read_latency,
                              read_history, history_events, check_history_last)


def wait_for(daemon, predicate, label, seconds=10):
    deadline = time.monotonic() + seconds
    while not predicate():
        check(daemon.poll() is None, f"daemon exited while waiting for {label}")
        check(time.monotonic() < deadline, f"timeout waiting for {label}")
        time.sleep(0.02)


def stop(daemon):
    if daemon.poll() is None:
        daemon.send_signal(signal.SIGINT)
        try:
            daemon.wait(timeout=10)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
            raise AssertionError("daemon did not stop")


def check_recovery(status, state, objects, last_error):
    """同时核对恢复状态、进程持有的对象数和最近一次清理错误"""
    check(status["state"] == state and int(status["residual-objects"]) == objects and
          int(status["last-error"]) == last_error, str(status))


def run_case(build, library, lcores, fault):
    """在线更新失败后清理并退出，再启动独立进程核对原来的两条规则"""
    with tempfile.TemporaryDirectory(prefix="dppd-recovery-") as temporary:
        directory = Path(temporary)
        sock, state = directory / "ctl.sock", directory / "state.bin"
        command = [str(build / "dppd"), "-l", lcores, "--no-huge", "--no-pci",
                   "-m", "64", "--file-prefix=" + directory.name,
                   "--vdev=net_ring0", "--vdev=net_ring1", "--", "--ports", "0,1",
                   "--queues", "1", "--mbufs", "1024", "--cache", "64",
                   "--rule-capacity", "4", "--control-socket", str(sock),
                   "--state-path", str(state)]
        client_env = dict(os.environ, LC_ALL="C")
        # 只有测试启动的 dppd 使用模拟驱动，dppctl 仍通过管理接口发请求
        client_env.pop("LD_PRELOAD", None)
        environment = dict(client_env, LD_PRELOAD=str(library), DPPD_TEST_FLOW_FAULT_MODE=fault)

        def ctl(*args, error=None):
            result = subprocess.run([str(build / "dppctl"), "--socket", str(sock),
                                     *map(str, args)], capture_output=True, text=True,
                                    timeout=5, env=client_env)
            if error is None:
                check(result.returncode == 0, result.stderr)
            else:
                check(result.returncode != 0 and f"({-error})" in result.stderr,
                      f"expected errno {error}: {result.stdout}{result.stderr}")
            return result.stdout

        # False → 安装 700/1 和 701/2 → 更新失败 → 重试清理 → 退出码 1
        # True  → 新进程读取同一个 state.bin → 核对旧版本 → 正常退出
        for replay in (False, True):
            log = directory / ("replay.log" if replay else "fault.log")
            with log.open("w") as output:
                daemon = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT,
                                          env=environment)
            telemetry = None
            try:
                wait_for(daemon, sock.exists, "management socket", seconds=15)
                telemetry = Telemetry(daemon, log)
                if replay:
                    page = fields(ctl("list").splitlines()[0])
                    check(page["total"] == "2" and page["repository-generation"] == "2",
                          str(page))
                    for rule_id, generation in [(700, 1), (701, 2)]:
                        rule = fields(ctl("get", rule_id).splitlines()[0])
                        check(rule["generation"] == str(generation) and rule["priority"] == "0",
                              str(rule))
                    # READY 时两个对象都是重新安装的正常规则
                    check_recovery(fields(ctl("reconcile-status")), "ready", 2, 0)
                    check_latency_commits(read_latency(ctl, telemetry), 0, 0, 2)
                    check(read_history(ctl, telemetry)["revision"] == 0, "replay reused failed history")
                    stop(daemon)
                    check(daemon.returncode == 0, log.read_text())
                    check(state.read_bytes() == saved, "replay changed the saved desired state")
                else:
                    created = ctl("apply-drop-batch", 0, 700, 701)
                    check(all(fields(line)["backend"] == "1" for line in created.splitlines()[1:]),
                          "flow interposition was not active: " + created)
                    saved = state.read_bytes()
                    # 请求带的是旧版本 1、2，新版本 3、4 由控制层分配
                    ctl("update-drop-batch", 0, 20, "require", 700, 1, 701, 2, error=errno.EUCLEAN)
                    # 更新响应早于 worker 停止，等主循环确认退出后再核对隔离状态
                    wait_for(daemon, lambda: "workers stopped" in log.read_text(), "worker stop")
                    status = fields(ctl("reconcile-status"))
                    # 创建失败 → 旧两条和新 700/3 仍在，删除失败 → 只剩旧 701/2
                    create_failed = fault == "create-rollback"
                    check_recovery(status, "reconciliation-required", 3 if create_failed else 1,
                                   -errno.EFAULT if create_failed else -errno.EIO)
                    # telemetry 从已发布副本读取隔离状态，同时保留原始错误和补偿错误
                    observed = fields(ctl("rule-metrics"))
                    telemetry.wait(lambda: telemetry.query("/dppd/rule_failures")["operations"] ==
                                   int(observed["operations"]))
                    report = telemetry.query("/dppd/rule_failures")
                    check(report["operation"] == "update-batch" and report["rule_count"] == 2,
                          str(report))
                    check(report["response_error"] == -errno.EUCLEAN and not report["last_applied"],
                          str(report))
                    check(report["stage"] == ("commit" if create_failed else "remove"), str(report))
                    check(report["rule_id"] == 701 and report["generation"] == (4 if create_failed else 2)
                          and report["compensation_rule_id"] == 700, str(report))
                    check(report["cause_error"] == (-errno.EIO if create_failed else -errno.EFAULT)
                          and report["compensation_error"] == int(status["last-error"]), str(report))
                    page = telemetry.query("/dppd/rules")
                    check(page["total"] == 2 and page["unavailable_rules"] == 2 and
                          page["hardware_objects"] == int(status["residual-objects"]), str(page))
                    row = telemetry.query("/dppd/rule", 700)
                    check(row["status_error"] == -errno.EUCLEAN and row["backend"] == "unknown", str(row))
                    # 未发布或随后被撤销的成功创建仍保留，失败的创建与失败恢复不产生样本
                    history = read_latency(ctl, telemetry)
                    check_latency_commits(history, 0, 0, 3 if create_failed else 4)
                    failures = read_history(ctl, telemetry)
                    check(failures["revision"] == failures["total"] == 1, str(failures))
                    original_failure = history_events(failures)[0]
                    check_history_last(original_failure, report)
                    # 隔离仍可证明管理线程存活，但停止的转发线程不能被报告为已就绪
                    health = fields(ctl("health"))
                    check(health["live"] == "yes" and health["ready"] == "no", str(health))
                    check(health["workers"] == "0/1" and "recovery-required" in health["reasons"],
                          str(health))
                    readiness = subprocess.run([str(build / "dppctl"), "--socket", str(sock), "ready"],
                                               env=client_env, capture_output=True, text=True, timeout=5)
                    check(readiness.returncode == 1 and fields(readiness.stdout)["ready"] == "no",
                          readiness.stdout + readiness.stderr)
                    # 隔离期间只允许读取已有画像，不能重新探测驱动或改变缓存版本
                    profile = ctl("capability-show", 0)
                    check(fields(profile)["started"] == "yes" and
                          int(fields(profile)["validations"]) > 0, profile)
                    check(ctl("capability-show", 0) == profile, "profile changed cached observations")
                    for request in [("ping",), ("list",), ("get", 700), ("rule-status", 700),
                                    ("probe-drop", 702, 0), ("probe-cache-clear", 0),
                                    ("persistence-flush",),
                                    ("update-drop-batch", 0, 30, "require", 700, 1, 701, 2)]:
                        ctl(*request, error=errno.EUCLEAN)
                    check(state.read_bytes() == saved, "isolation changed the old snapshot")
                    check(fields(ctl("rule-metrics")) == observed and
                          telemetry.query("/dppd/rule_failures") == report,
                          "rejected protocol requests changed completed control metrics")
                    check(read_latency(ctl, telemetry) == history, "isolated read changed installation history")
                    check(read_history(ctl, telemetry) == failures, "blocked requests added history events")
                    # 第一次重试仍有一个删除失败，其他能删除的对象已经清掉
                    ctl("reconcile-retry", error=errno.EUCLEAN)
                    telemetry.wait(lambda: telemetry.query("/dppd/rule_failures")["operations"] ==
                                   report["operations"] + 1)
                    retried_failure = telemetry.query("/dppd/rule_failures")
                    check(retried_failure["stage"] == "reconcile" and
                          retried_failure["cause_error"] == -errno.EFAULT, str(retried_failure))
                    status = fields(ctl("reconcile-status"))
                    check_recovery(status, "reconciliation-required", 1, -errno.EFAULT)
                    check(state.read_bytes() == saved, "failed retry changed the saved desired state")
                    check(read_latency(ctl, telemetry) == history, "retry deleted installation history")
                    retried_history = read_history(ctl, telemetry)
                    records = history_events(retried_history)
                    check(retried_history["revision"] == 2 and len(records) == 2 and
                          records[0] == original_failure, "retry replaced the original failure")
                    check_history_last(records[1], retried_failure)
                    ctl("rule-history", 0, failures["revision"], error=errno.ESTALE)
                    check(read_history(ctl, telemetry) == retried_history, "stale query added a failure")
                    ctl("ping", error=errno.EUCLEAN)
                    telemetry.close()
                    # 第二次重试清空句柄，原进程退出，配置文件留给下一轮启动
                    retried = fields(ctl("reconcile-retry"))
                    check_recovery(retried, "restart-required", 0, 0)
                    daemon.wait(timeout=10)
                    check(daemon.returncode == 1, f"unexpected exit status {daemon.returncode}")
                    check(state.read_bytes() == saved, "retry changed the saved desired state")
                check(not sock.exists(), "control socket was not removed")
                check("live-flows=0" in log.read_text(), "fixture handles leaked")
            except Exception:
                print(log.read_text(), flush=True)
                raise
            finally:
                if telemetry is not None:
                    telemetry.close()
                stop(daemon)
        print(f"PASS {fault}: worker stop, isolation, failed/successful retry, exit, snapshot replay")


def run_startup_case(build, library, lcores):
    """A 保存两条规则 → B 重放失败，隔离清理后退出 → C 从原文件恢复"""
    with tempfile.TemporaryDirectory(prefix="dppd-replay-telemetry-") as temporary:
        directory = Path(temporary)
        sock, state = directory / "ctl.sock", directory / "state.bin"
        command = [str(build / "dppd"), "-l", lcores, "--no-huge", "--no-pci", "-m", "64",
                   "--file-prefix=" + directory.name, "--vdev=net_ring0", "--vdev=net_ring1",
                   "--", "--ports", "0,1", "--queues", "1", "--mbufs", "1024", "--cache", "0",
                   "--rule-capacity", "4", "--control-socket", str(sock), "--state-path", str(state)]
        client_env = {key: value for key, value in os.environ.items()
                      if key != "LD_PRELOAD" and not key.startswith("DPPD_TEST_")}
        client_env["LC_ALL"] = "C"

        def ctl(*tokens, error=None):
            """只向本实例管理接口发送请求，CLI 自身不加载故障注入库"""
            result = subprocess.run([str(build / "dppctl"), "--socket", str(sock), *map(str, tokens)],
                                    env=client_env, capture_output=True, text=True, timeout=5)
            check(result.returncode == (0 if error is None else 1), result.stdout + result.stderr)
            if error is not None:
                check(f"({-error})" in result.stderr, result.stderr)
            return result.stdout

        def start(name, mode):
            """首次建表和最后重放不触发故障，中间启动独立注入重放错误"""
            log = directory / name
            environment = dict(client_env, LD_PRELOAD=str(library), DPPD_TEST_FLOW_FAULT_MODE=mode)
            with log.open("w") as output:
                daemon = subprocess.Popen(command, env=environment, stdout=output, stderr=subprocess.STDOUT)
            return daemon, log

        daemon, log = start("baseline.log", "create-rollback")
        try:
            wait_for(daemon, sock.exists, "baseline management socket")
            wait_for(daemon, lambda: fields(ctl("health"))["ready"] == "yes", "baseline readiness")
            ctl("apply-drop-batch", 0, 700, 701)
            saved = state.read_bytes()
        finally:
            stop(daemon)
        check(daemon.returncode == 0 and "live-flows=0" in log.read_text(), log.read_text())

        daemon, log = start("isolated.log", "replay-rollback")
        telemetry = None
        try:
            wait_for(daemon, sock.exists, "startup isolation management socket")
            # 主线程开始处理请求时，首份遥测数据已发布
            health = fields(ctl("health").splitlines()[0])
            reasons = set(health["reasons"].split(","))
            check(health["live"] == "yes" and health["ready"] == "no" and health["workers"] == "0/1",
                  str(health))
            check({"workers-not-running", "recovery-required"} <= reasons and "stop-requested" not in reasons,
                  str(health))
            check(health["persistence-enabled"] == "no" and health["rules"] == "0" and
                  health["persisted-generation"] == health["current-generation"] == "0", str(health))
            check_recovery(fields(ctl("reconcile-status")), "reconciliation-required", 1, -errno.EFAULT)
            telemetry = Telemetry(daemon, log)
            report = telemetry.query("/dppd/rule_failures")
            check(report["operations"] == 1 and report["failed"] == 1 and report["operation"] == "restore",
                  str(report))
            check(report["stage"] == "commit" and report["rule_id"] == 701 and report["generation"] == 2,
                  str(report))
            check(report["cause_error"] == -errno.EIO and report["response_error"] == -errno.EUCLEAN and
                  report["compensation_error"] == -errno.EFAULT and report["compensation_rule_id"] == 700,
                  str(report))
            check(not report["last_applied"] and report["rule_count"] == 2, str(report))
            observed = fields(ctl("rule-metrics"))
            check(observed["operations"] == "1" and observed["cause-error"] == str(-errno.EIO), str(observed))
            # 文件有两条，规则表为空，驱动只剩 700 的句柄
            page = telemetry.query("/dppd/rules")
            check(page["total"] == 0 and page["hardware_objects"] == 1 and page["recovery_state"] != 0,
                  str(page))
            check(page["persistence_enabled"] == page["repository_generation"] == page["persisted_generation"] == 0
                  and page["recovery_error"] == -errno.EFAULT and state.read_bytes() == saved, str(page))
            check(telemetry.query("/dppd/rule", 700) is None, "unpublished actual object became desired state")
            history = read_latency(ctl, telemetry)
            check_latency_commits(history, 0, 0, 1)
            failures = read_history(ctl, telemetry)
            check(failures["revision"] == failures["total"] == 1, str(failures))
            original_failure = history_events(failures)[0]
            check_history_last(original_failure, report)
            ctl("apply-drop", 702, 0, 0, error=errno.EUCLEAN)
            check(fields(ctl("rule-metrics")) == observed and state.read_bytes() == saved,
                  "blocked write changed snapshot")
            check(read_history(ctl, telemetry) == failures, "startup isolation write changed history")
            ctl("reconcile-retry", error=errno.EUCLEAN)
            check_recovery(fields(ctl("reconcile-status")), "reconciliation-required", 1, -errno.EFAULT)
            telemetry.wait(lambda: telemetry.query("/dppd/rule_failures")["operations"] == 2)
            report = telemetry.query("/dppd/rule_failures")
            check(report["stage"] == "reconcile" and report["cause_error"] == -errno.EFAULT, str(report))
            check(read_latency(ctl, telemetry) == history, "startup retry changed installation history")
            records = history_events(read_history(ctl, telemetry))
            check(len(records) == 2 and records[0] == original_failure, "startup retry lost original cause")
            check_history_last(records[1], report)
            telemetry.close()
            # 成功响应后进程就会退出，直接从响应核对剩余对象数
            check_recovery(fields(ctl("reconcile-retry")), "restart-required", 0, 0)
            daemon.wait(timeout=10)
            check(daemon.returncode == 1 and state.read_bytes() == saved and not sock.exists(), log.read_text())
            check("entering recovery isolation" in log.read_text() and "residual flows cleared" in log.read_text()
                  and "rule recovery required; workers stopped" not in log.read_text(), log.read_text())
            check("live-flows=0" in log.read_text(), "startup isolation leaked handles")
        except Exception:
            print(log.read_text(), flush=True)
            raise
        finally:
            if telemetry is not None:
                telemetry.close()
            stop(daemon)

        daemon, log = start("recovered.log", "create-rollback")
        try:
            wait_for(daemon, sock.exists, "recovered socket")
            wait_for(daemon, lambda: fields(ctl("health"))["ready"] == "yes", "recovered readiness")
            recovered = fields(ctl("health").splitlines()[0])
            check(recovered["workers"] == "1/1" and recovered["persistence-enabled"] == "yes" and
                  recovered["persisted-generation"] == recovered["current-generation"] == "2", str(recovered))
            check_recovery(fields(ctl("reconcile-status")), "ready", 2, 0)
            for rule_id, version in [(700, 1), (701, 2)]:
                restored = fields(ctl("get", rule_id).splitlines()[0])
                check(restored["generation"] == str(version) and restored["priority"] == "0", str(restored))
            check(fields(ctl("list"))["total"] == "2" and state.read_bytes() == saved,
                  "successful restart changed original snapshot")
            check(fields(ctl("rule-metrics"))["operations"] == "1", "restart reused failed epoch")
            restarted = Telemetry(daemon, log)
            try:
                check_latency_commits(read_latency(ctl, restarted), 0, 0, 2)
                check(read_history(ctl, restarted)["revision"] == 0, "recovered process reused history")
            finally:
                restarted.close()
        finally:
            stop(daemon)
        check(daemon.returncode == 0 and "live-flows=0" in log.read_text(), log.read_text())
        print("PASS startup replay: no worker start, telemetry failure details, isolated retries, clean replay",
              flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--lcores", default="0,1")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    library = build / "tests/integration/libdppd_flow_faults.so"
    check(library.is_file(), f"build with -Dtests=true first: {library}")
    for fault in ("create-rollback", "delete-restore"):
        run_case(build, library, args.lcores, fault)
    run_startup_case(build, library, args.lcores)


if __name__ == "__main__":
    main()
