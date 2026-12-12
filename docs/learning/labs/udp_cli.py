"""在实验临时目录编译 dppctl 的原始命令构造器，跳过 Unix socket 收发和输出"""

import re
import subprocess

from run_transfer import LAB, ROOT


def compile_cli(temp, gcc):
    cli = ROOT / "app/dppctl"
    source = (cli / "main.c").read_text(encoding="utf8")

    # 只截取完整函数，保留 build_request 的命令分发及原始参数检查
    def span(first, last):
        start = source.index("static int " + first + "(")
        end = re.search(r"^static (?:int|void) " + last + r"\([^;{]*\)\s*\{.*?^\}", source[start:], re.M | re.S)
        if not end:
            raise ValueError(f"找不到 dppctl 函数 {last}")
        line = source.count("\n", 0, start) + 1
        return f'#line {line} "app/dppctl/main.c"\n' + source[start:start + end.end()]

    parser = [span("parse_u64", "initialize_request"),
              span("parse_acl_range", "build_acl_request"),
              span("build_request", "build_request")]
    (temp / "udp_parser.inc").write_text("\n".join(parser), encoding="utf8")
    subprocess.run([*gcc, "-I", cli, "-c", LAB / "udp_cli.c"], cwd=temp, check=True)
    return ["udp_cli.o"]
