"""在 Windows 临时目录运行共享计数器单测的正常删除与同版本重试两个场景"""

from difflib import unified_diff
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from run_transfer import LAB, ROOT, link, prepare


def compile_lab(temp, name="shared_retry"):
    prepare(temp)
    (temp / "sys").mkdir()
    for header in ("sys/file.h", "sys/random.h"):
        (temp / header).touch()
    gcc = ["gcc", "-std=gnu11", "-O0", "-g", "-pthread", "-I", temp, "-I", ROOT / "include",
           "-I", ROOT / "tests/unit", "-include", LAB / "count_compat.h"]
    subprocess.run([*gcc, "-include", LAB / "shared_retry_compat.h", "-c", ROOT / "lib/control/recovery_guard.c"],
                   cwd=temp, check=True)
    modules = ["control/transaction", "control/slot_index", "control/rule", "control/tap_content", "offload/capability",
               "offload/rte_flow_backend", "observability/rule_latency"]
    sources = [ROOT / "lib" / (module + ".c") for module in modules]
    sources.extend([temp / "traps.c", LAB / (name + ".c")])
    subprocess.run([*gcc, "-c", *sources], cwd=temp, check=True)
    objects = [src.stem + ".o" for src in sources] + ["recovery_guard.o"]
    return link(temp, gcc, objects, name)


def run(name="shared_retry"):
    with TemporaryDirectory(prefix=f"dppd-{name}-") as directory:
        temp = Path(directory)
        exe = compile_lab(temp, name)
        proc = subprocess.run([exe], cwd=temp, capture_output=True, text=True, timeout=30)
        if proc.returncode:
            raise RuntimeError(f"exit={proc.returncode}\n{proc.stdout}{proc.stderr}")
        return proc.stdout.splitlines()


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("本实验使用 Windows MinGW，Linux 可运行项目的共享计数器恢复单测")
    events = run()
    print("\n".join(events))
    reference = (LAB / "shared-retry-results.txt").read_text(encoding="utf8").splitlines()
    if events != reference:
        sys.exit("\n".join(unified_diff(reference, events, "expected", "actual", lineterm="")))
