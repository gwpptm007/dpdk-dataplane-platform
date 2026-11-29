"""检查公共头文件的直接 include 图，可按需导出完整 Graphviz DOT。"""

import argparse
import json
import re
from graphlib import CycleError, TopologicalSorter
from pathlib import Path


PUBLIC = Path(__file__).resolve().parents[2] / "include" / "dppd"
TOKENS = re.compile(r'''("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|/\*.*?\*/|//[^\n]*''', re.S)
INCLUDE = re.compile(r'^\s*#\s*include\b(.*)$', re.M)


def dependencies(root):
    root = root.resolve()
    graph = {path: set() for path in sorted(root.rglob("*.h"))}
    if not graph:
        raise ValueError(f"no public headers in {root}")
    for path, edges in graph.items():
        # C 先拼接续行，再去注释；保留换行，避免把前一行的代码拼进预处理指令。
        source = path.read_text(encoding="utf-8-sig").replace("\\\n", "")
        source = TOKENS.sub(lambda m: m.group(1) or " " + "\n" * m[0].count("\n"), source)
        for argument in INCLUDE.findall(source):
            match = re.fullmatch(r'\s*(?:"([^"]+)"|<([^>]+)>)\s*', argument)
            if not match:
                raise ValueError(f"{path.name}: unresolved include {argument.strip()}")
            quoted, angle = match.groups()
            name = quoted or angle
            target = (root.parent / name).resolve()
            if quoted and (path.parent / name).is_file():
                target = (path.parent / name).resolve()
            if target in graph:
                edges.add(target)
            elif name.startswith("dppd/"):
                raise ValueError(f"{path.name}: missing public header {name}")
    return {path.relative_to(root).as_posix(): sorted(dep.relative_to(root).as_posix() for dep in deps)
            for path, deps in graph.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dot", action="store_true", help="输出完整依赖图，箭头从使用者指向所需的头文件")
    args = parser.parse_args()
    try:
        graph = dependencies(PUBLIC)
        tuple(TopologicalSorter(graph).static_order())
    except CycleError as error:
        # graphlib 输出前置依赖到使用者，翻转后可逐对追到实际 include。
        raise SystemExit("public header include cycle: " + " -> ".join(reversed(error.args[1])))
    except ValueError as error:
        raise SystemExit(str(error))

    if args.dot:
        print("digraph public_headers {")
        for name, edges in graph.items():
            print(f"  {json.dumps(name)};")
            for edge in edges:
                print(f"  {json.dumps(name)} -> {json.dumps(edge)};")
        print("}")
    else:
        print(f"{len(graph)} public headers, {sum(map(len, graph.values()))} direct dependencies, no cycles")


if __name__ == "__main__":
    main()
