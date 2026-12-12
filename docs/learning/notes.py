import json
import re
from html import escape
from os.path import relpath
from pathlib import Path
from unicodedata import numeric
from urllib.parse import unquote, urlsplit, urlunsplit

from markdown import Markdown
from markdown.extensions import Extension
from markdown.extensions.toc import TocExtension, slugify_unicode
from markdown.treeprocessors import Treeprocessor


NOTES = {
    "conntrack.md": ("conntrack", "连接跟踪"),
    "startup/startup-stop.md": ("startup", "启动、运行与停止"),
    "device-recovery.md": ("device-recovery", "设备复位与恢复"),
    "hardware-rules.md": ("hardware-rules", "硬件规则"),
    "project-review.md": ("project-review", "源码复盘"),
    "ipv4-arp.md": ("ipv4-arp", "IPv4 动态 ARP"),
    "stats.md": ("stats", "报文收发统计"),
    "tunnel.md": ("tunnel", "隧道报文解析"),
    "transfer.md": ("transfer", "网卡交换规则"),
    "durable-request.md": ("durable-request", "受管规则请求"),
    "managed-health.md": ("managed-health", "受管数据面的健康与就绪"),
    "managed-release.md": ("managed-release", "受管实例的发布与切换"),
    "rx-tx.md": ("rx-tx", "DPDK 收发原理"),
    "performance.md": ("performance", "高性能编程"),
    "count-debug.md": ("count-debug", "独立开发与调试"),
    "flow-query.md": ("flow-query", "深入网卡卸载"),
    "transfer-review.md": ("transfer-review", "独立复盘交换规则"),
    "transfer-rollback.md": ("transfer-rollback", "事务回滚与故障恢复"),
    "process-replay.md": ("process-replay", "进程退出与规则恢复"),
    "startup-isolation.md": ("startup-isolation", "启动隔离与故障清理"),
    "shared-recovery.md": ("shared-recovery", "共享计数器异常退出与恢复"),
    "shared-retry.md": ("shared-retry", "同版本重试与共享对象引用"),
    "shared-faults.md": ("shared-faults", "共享计数器的七种故障"),
    "udp-path.md": ("udp-path", "UDP 9000 架构复盘"),
    "count-error.md": ("count-error", "改进 count 版本提示"),
    "linux-debug.md": ("linux-debug", "Linux 双进程调试"),
    "memory-dma.md": ("memory-dma", "DPDK 内存、大页与 DMA"),
    "pmd-io.md": ("pmd-io", "PMD 与网卡收发"),
    "multicore.md": ("multicore", "多核并发与内存模型"),
    "throughput.md": ("throughput", "性能压测与瓶颈定位"),
    "nic-proof.md": ("nic-proof", "真机硬件卸载"),
    "rule-inspect.md": ("rule-inspect", "独立设计与开发业务模块"),
    "independent-practice.md": ("practice", "独立实战计划"),
    "startup/mbuf-cycle.md": ("mbuf", "mbuf 内存池与收发"),
    "rule-management-principles.md": ("rules", "规则管理原理"),
    "progress-14.36.md": ("progress-1436", "14.36 进度盘点"),
    "progress-24.8.md": ("progress-248", "24.8 项目架构与进度"),
}


def note_href(href):
    url = urlsplit(href)
    if url.path not in NOTES or url.scheme or url.netloc:
        return href
    note, _ = NOTES[url.path]
    anchor = note + ("--" + unquote(url.fragment) if url.fragment else "")
    return f"notes.html#{anchor}"


class NoteLinks(Treeprocessor):
    def run(self, tree):
        for node in tree.iter():
            attribute = {"a": "href", "img": "src"}.get(node.tag)
            if attribute is None or attribute not in node.attrib:
                continue
            url = urlsplit(node.attrib[attribute])
            if url.scheme or url.netloc:
                continue
            if not url.path:
                if url.fragment:
                    node.set(attribute, f"#{self.note}--{url.fragment}")
                continue
            path = (self.md.source.parent / unquote(url.path)).resolve()
            relative = Path(relpath(path, self.md.output)).as_posix()
            if relative == "README.md":
                relative = "index.html"
            elif path.is_file() and path in self.md.source_views:
                relative = self.md.source_views[path]
            local = urlunsplit(("", "", relative, url.query, url.fragment))
            node.set(attribute, note_href(local))


class NoteLinksExtension(Extension):
    def __init__(self, note):
        self.note = note
        super().__init__()

    def extendMarkdown(self, md):
        links = NoteLinks(md)
        links.note = self.note
        md.treeprocessors.register(links, "note_links", 6)


def link_architecture_chapters(body):
    """用本篇目录里的章节链接增强纯文本架构图，Markdown 保留可复制的原图"""
    chapters = {int(number): (href, title) for href, number, title in
                re.findall(r'<td><a href="([^"]+)">(\d+) ([^<]+)</a>', body)}

    def chapter(match):
        number = int(numeric(match[0]))
        href, title = chapters[number]
        label = f"第 {number} 章 {title}"
        return f'<a href="{href}" aria-label="{label}" title="{label}">{number}</a>'

    def diagram(match):
        rows = []
        for line in match[1].splitlines():
            if "┴" in line or "┬" in line:
                shape = "split" if "┴" in line else "join"
                rows.append(f'<div class="connector {shape}" aria-hidden="true"></div>')
                continue
            columns = re.split(r" {3,}", line.strip())
            kind = "connector" if re.fullmatch(r"[│▼┌─┴┐└┬┘ ]+", line) else "layer"
            cells = "".join(f"<span>{text}</span>" for text in columns)
            rows.append(f'<div class="{kind}">{re.sub("[①-⑳㉑-㉔]", chapter, cells)}</div>')
        return '<figure class="architecture-map" aria-label="项目分层与各章入口">' + "".join(rows) + "</figure>"

    return re.sub(r'<pre><code class="language-text">(.+?)</code></pre>', diagram, body, count=1, flags=re.S)


def udp_lab(output, ref):
    """源码行号随注释变化，构建时按函数和语句定位图中每个入口"""
    cli = "app/dppctl/main.c"
    control = "lib/control/control.c"
    anchors = {
        "request": (cli, "main", "rc = build_request(argc - argument"),
        "count": (cli, "build_request", 'if (argc == 3 && (strcmp(argv[0], "count")'),
        "acl": (cli, "build_request", 'if (argc >= 1 && (strcmp(argv[0], "acl-set")'),
        "filter": (cli, "build_request", 'if (argc >= 10 && strcmp(argv[0], "apply-filter")'),
        "delete": (cli, "build_request", 'if (argc == 3 && strcmp(argv[0], "delete")'),
        "generation": (control, "control_apply_impl", "candidate.generation = dppd_rule_repository_generation"),
        "query": (control, "dppd_control_query_count", "if (dppd_software_backend_contains_version("),
        "update": (control, "control_apply_impl", "rc = remove_actual_rule(service, existing.id"),
        "remove": (control, "control_remove_impl", "rc = remove_actual_rule(service, rule_id"),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    log = (output / "labs" / "udp-path-results.txt").read_text(encoding="utf-8")
    return (f'<div id="udp-path-lab" data-links="{escape(json.dumps(links))}" hidden>'
            f'<pre class="udp-log">{escape(log)}</pre></div>')


def linux_debug_lab(ref):
    """把两个进程的收发和分支对应到当前源码"""
    cli = "app/dppctl/main.c"
    server = "lib/management/server.c"
    anchors = {
        "entry": (cli, "main", "rc = exchange(socket_path"),
        "connect": (cli, "exchange", "if (connect(fd,"),
        "send": (cli, "exchange", "bytes = send(fd,"),
        "poll": (server, "dppd_management_poll", "received = recv(client,"),
        "query": ("lib/control/control.c", "dppd_control_query_count", "if (expected_generation !="),
        "reply": (server, "dppd_management_handle", "response->status = rc;"),
        "recv": (cli, "exchange", "bytes = recv(fd,"),
        "hint": (cli, "main", "if (request.operation == DPPD_MANAGEMENT_RULE_COUNT_QUERY && status == -ESTALE"),
        "success": (cli, "print_response", 'printf("count rule='),
        "transport": (cli, "main", "dppctl: transport failed:"),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    return f'<div id="linux-debug-lab" data-links="{escape(json.dumps(links))}" hidden></div>'


def memory_dma_lab(ref):
    """让四种缓冲区状态分别指向实验里的实际操作"""
    source = "docs/learning/labs/memory_dma.c"
    links = {op: ref(source, "pass_frame" if op == "free" else "make_frame",
                     f"rte_pktmbuf_{op}(", n=1)["sourceHref"]
             for op in ("alloc", "append", "prepend", "free")}
    return f'<div id="memory-dma-lab" data-links="{escape(json.dumps(links))}" hidden></div>'


def pmd_io_lab(ref):
    """把三个发送场景连到收包、交接、释放和出环的位置"""
    worker = "lib/dataplane/worker.c"
    anchors = {
        "rx": (worker, "process_ingress", "rte_eth_rx_burst("),
        "tx": (worker, "flush_egress", "rte_eth_tx_burst("),
        "free": (worker, "flush_egress", "free_packets(packets + sent,"),
        "drain": ("docs/learning/labs/pmd_io.c", "drain", "rte_ring_dequeue("),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    return f'<div id="pmd-io-lab" data-links="{escape(json.dumps(links))}" hidden></div>'


def multicore_lab(ref):
    """把暂停、发布、检查、回收四个时刻连到实验和项目源码"""
    lab = "docs/learning/labs/multicore.c"
    software = "lib/dataplane/software_backend.c"
    anchors = {
        "hold": (lab, "hold_b", "while (!atomic_load_explicit(&lab->resume"),
        "publish": (software, "publish_locked", "atomic_exchange_explicit(&backend->active"),
        "check": (software, "reclaim_locked", "rte_rcu_qsbr_check("),
        "reclaim": (lab, "overlap", "dppd_software_backend_reclaim(software);\n    assert(!pending(software));"),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    return f'<div id="multicore-lab" data-links="{escape(json.dumps(links))}" hidden></div>'


def throughput_lab(ref, output):
    """把原始计数和耗时嵌入页面，离线查看时也能复算各组出口速率"""
    worker = "lib/dataplane/worker.c"
    anchors = {
        "read": ("lib/runtime/runtime.c", "dppd_runtime_stats_read", "dppd_stats_read(&runtime->workers[i].stats"),
        "burst": (worker, "process_ingress", "rte_eth_rx_burst("),
        "drop": (worker, "flush_egress", "output->tx_queue_drops +="),
        "drain": ("docs/learning/labs/throughput.c", "drain", "rte_ring_dequeue_bulk("),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    rows = (output / "labs" / "throughput-results.csv").read_text(encoding="utf-8")
    return f'<div id="throughput-lab" data-links="{escape(json.dumps(links))}" hidden>{escape(rows)}</div>'


def nic_proof_lab(ref, output):
    """把两轮实测放入页面，网卡执行的假设只在对照图中推算"""
    control = "lib/control/control.c"
    anchors = {
        "fallback": (control, "control_apply_impl", "if (rc != 0 && candidate.fallback =="),
        "query": (control, "dppd_control_query_count", "if (dppd_software_backend_contains_version("),
        "worker": ("lib/dataplane/worker.c", "process_batch", "dppd_stats_add(&worker->stats, &delta);"),
        "receive": ("docs/learning/labs/nic_proof.c", "receive", "rte_ring_dequeue("),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    raw = (output / "labs" / "nic-proof-results.json").read_text(encoding="utf-8")
    return f'<div id="nic-proof-lab" data-links="{escape(json.dumps(links))}" hidden>{escape(raw)}</div>'


def rule_inspect_lab(ref, output):
    """把命令实测输出连到参数解析、安装状态、计数查询和打印位置"""
    cli = "app/dppctl/main.c"
    server = "lib/management/server.c"
    anchors = {
        "request": (cli, "build_request", "initialize_request(request, DPPD_MANAGEMENT_RULE_INSPECT);"),
        "status": (server, "inspect_rule", "dppd_control_rule_status("),
        "count": (server, "inspect_rule", "dppd_control_query_count("),
        "print": (cli, "print_response", "rule-inspect rule="),
    }
    links = {key: ref(*position, n=1)["sourceHref"] for key, position in anchors.items()}
    raw = (output / "labs" / "rule-inspect-results.json").read_text(encoding="utf-8")
    return f'<div id="rule-inspect-lab" data-links="{escape(json.dumps(links))}" hidden>{escape(raw)}</div>'


def build_notes(output, source_views, ref):
    tabs = []
    articles = []
    for relative, (note, title) in NOTES.items():
        source = output / relative
        markdown = source.read_text(encoding="utf-8")
        diagram = output / "diagrams" / (source.stem + ".svg")
        if diagram.is_file():
            image = Path(relpath(diagram, source.parent)).as_posix()
            markdown = re.sub(r"(?ms)^```mermaid\n.+?^```$", f"[![{title}流程图]({image})]({image})", markdown, count=1)

        renderer = Markdown(extensions=[
            "fenced_code", "tables",
            TocExtension(slugify=lambda name, separator: f"{note}--{slugify_unicode(name, separator)}"),
            NoteLinksExtension(note),
        ])
        renderer.source = source
        renderer.output = output
        renderer.source_views = source_views
        body = renderer.convert(markdown)
        if note == "progress-248":
            body = link_architecture_chapters(body)
        if note == "udp-path":
            body = body.replace('<div id="udp-path-lab" hidden></div>', udp_lab(output, ref))
        elif note == "count-error":
            log = (output / "labs" / "count-error-results.txt").read_text(encoding="utf-8")
            body = body.replace('<div id="count-error-lab" hidden></div>',
                                f'<div id="count-error-lab" hidden>{escape(log)}</div>')
        elif note == "linux-debug":
            body = body.replace('<div id="linux-debug-lab" hidden></div>', linux_debug_lab(ref))
        elif note == "memory-dma":
            body = body.replace('<div id="memory-dma-lab" hidden></div>', memory_dma_lab(ref))
        elif note == "pmd-io":
            body = body.replace('<div id="pmd-io-lab" hidden></div>', pmd_io_lab(ref))
        elif note == "multicore":
            body = body.replace('<div id="multicore-lab" hidden></div>', multicore_lab(ref))
        elif note == "throughput":
            body = body.replace('<div id="throughput-lab" hidden></div>', throughput_lab(ref, output))
        elif note == "nic-proof":
            body = body.replace('<div id="nic-proof-lab" hidden></div>', nic_proof_lab(ref, output))
        elif note == "rule-inspect":
            body = body.replace('<div id="rule-inspect-lab" hidden></div>', rule_inspect_lab(ref, output))
        tabs.append(f'<a href="#{note}">{escape(title)}</a>')
        hidden = " hidden" if articles else ""
        articles.append(f'<article class="note" id="{note}"{hidden}>'
                        f'<details class="contents"><summary>本篇目录</summary>{renderer.toc}</details>'
                        f'<div class="note-body">{body}</div></article>')

    template = (output / "notes-template.html").read_text(encoding="utf-8")
    page = template.replace("__NOTE_TABS__", "\n".join(tabs)).replace("__NOTE_ARTICLES__", "\n".join(articles))
    (output / "notes.html").write_text(page, encoding="utf-8")
