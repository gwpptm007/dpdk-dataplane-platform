"""在 Windows 临时目录复跑共享计数器单测 faults 的全部故障模式"""

from argparse import ArgumentParser
from difflib import unified_diff
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_shared_retry import compile_lab, run
from run_transfer import LAB


def verify_sync_failures():
    """用条件断点核对进入同步失败分支的模式与调用次数"""
    with TemporaryDirectory(prefix="dppd-faults-gdb-") as directory:
        temp = Path(directory)
        exe = compile_lab(temp, "shared_faults")
        script = temp / "sync.gdb"
        script.write_text(r"""
break __wrap_fsync if fail_sync != 0 && sync_calls + 1 == fail_sync
commands
    silent
    printf "sync-error mode=%u call=%u\n", modes - 1, fail_sync
    continue
end
run
quit $_exitcode
""", encoding="ascii")
        proc = subprocess.run(["gdb", "-nx", "-batch", "-x", script, exe],
                              cwd=temp, capture_output=True, text=True, timeout=45)
        hits = [line for line in proc.stdout.splitlines() if line.startswith("sync-error ")]
        expected = [f"sync-error mode={mode} call={call}" for mode, call in [(0, 2), (1, 3), (6, 4)]]
        if proc.returncode or hits != expected:
            raise RuntimeError(f"GDB exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
        print("\n".join(hits))


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--gdb", action="store_true", help="额外用 GDB 验证三次同步失败")
    options = parser.parse_args()
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW，Linux 可运行项目的共享计数器恢复单测")
    events = run("shared_faults")
    print("\n".join(events))
    reference = (LAB / "shared-faults-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
    if options.gdb:
        verify_sync_failures()
