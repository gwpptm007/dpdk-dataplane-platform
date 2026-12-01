import re
from html import escape
from os.path import relpath
from pathlib import Path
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
    "startup/mbuf-cycle.md": ("mbuf", "mbuf 内存池与收发"),
    "rule-management-principles.md": ("rules", "规则管理原理"),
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


def build_notes(output, source_views):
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
        tabs.append(f'<a href="#{note}">{escape(title)}</a>')
        hidden = " hidden" if articles else ""
        articles.append(f'<article class="note" id="{note}"{hidden}>'
                        f'<details class="contents"><summary>本篇目录</summary>{renderer.toc}</details>'
                        f'<div class="note-body">{body}</div></article>')

    template = (output / "notes-template.html").read_text(encoding="utf-8")
    page = template.replace("__NOTE_TABS__", "\n".join(tabs)).replace("__NOTE_ARTICLES__", "\n".join(articles))
    (output / "notes.html").write_text(page, encoding="utf-8")
