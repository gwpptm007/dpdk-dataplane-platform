"""Windows 三进程启动实验，执行控制层和故障注入代码，不启动 dppd、worker 或管理服务"""

from difflib import unified_diff
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_recovery_replay import LAB, compile_lab


def run():
    # 首尾只创建两次，达不到 create-rollback 的第 4 次故障
    phases = [
        ("baseline", "create-rollback", 0),
        ("isolated", "replay-rollback", 1),
        ("recovered", "create-rollback", 0),
    ]
    with TemporaryDirectory(prefix="dppd-startup-") as directory:
        exe = compile_lab(Path(directory))
        state = exe.parent / "state.bin"
        saved = None
        for phase, fault, expected in phases:
            env = dict(os.environ, DPPD_TEST_FLOW_FAULT_MODE=fault)
            proc = subprocess.run([exe, phase], cwd=directory, env=env, capture_output=True, text=True, timeout=30)
            if proc.returncode != expected or "[dppd-test] live-flows=0" not in proc.stderr:
                raise RuntimeError(f"{phase} exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
            # 用 Python 留存第一轮原始字节，后续进程只能读取同一份快照
            if saved is None:
                saved = (exe.parent / "baseline.bin").read_bytes()
            if not saved or state.read_bytes() != saved:
                raise RuntimeError(f"{phase} 的状态文件与首次保存的副本不一致")
            yield f"process={phase} mode={fault}"
            yield from proc.stdout.splitlines()
            yield f"exit={proc.returncode} live=0 snapshot=unchanged"


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW，Linux 可运行 tests/integration/recovery_isolation.py")
    events = list(run())
    print("\n".join(events))
    reference = (LAB / "startup-isolation-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
