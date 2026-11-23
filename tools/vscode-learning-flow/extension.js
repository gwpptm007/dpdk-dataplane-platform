"use strict";

const vscode = require("vscode");
const routeIndex = require("./routes/index.json");
const routes = new Map(routeIndex.map(route => {
    const steps = route.id === "acl" ? require("./steps.json") : require(`./routes/${route.id}.json`);
    return [route.id, { ...route, steps: new Map(steps.map(step => [step.id, step])) }];
}));

function findRange(document, step) {
    const lines = document.getText().split(/\r?\n/);
    const matches = [];
    for (const [index, line] of lines.entries()) {
        if (line.trim() === step.start)
            matches.push(index);
    }
    if (matches.length !== 1)
        throw new Error(`源码定位点${matches.length ? "有多处" : "已找不到"}，请检查 ${step.file}`);

    const start = matches[0];
    const end = lines.findIndex((line, index) =>
        index >= start && index <= start + 24 && line.trim() === step.end);
    if (end < start)
        throw new Error(`源码高亮结束位置已变化，请检查 ${step.file}`);
    return new vscode.Range(start, 0, end, lines[end].length);
}

async function findProject() {
    const folders = vscode.workspace.workspaceFolders ?? [];
    const active = vscode.window.activeTextEditor?.document.uri;
    const preferred = active && vscode.workspace.getWorkspaceFolder(active);
    for (const folder of [...new Set([preferred, ...folders])]) {
        if (!folder)
            continue;
        try {
            await vscode.workspace.fs.stat(vscode.Uri.joinPath(folder.uri, "lib/runtime/managed.c"));
            return folder;
        } catch {
            // Continue checking other workspace folders.
        }
    }
    return undefined;
}

function escapeHtml(text) {
    return text.replace(/[&<>"']/g, char => ({
        "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
    })[char]);
}

function html(view, media) {
    const asset = name => view.asWebviewUri(vscode.Uri.joinPath(media, name));
    const node = step => {
        return `<button class="step" type="button"
                data-step="${escapeHtml(step.id)}" data-detail="${escapeHtml(step.detail)}">
          <span class="step-heading">${escapeHtml(step.title)}</span>
          <span class="summary">${escapeHtml(step.summary)}</span>
          <code>${escapeHtml(step.symbol)}</code>
        </button>`;
    };
    const phase = (route, { title, lead, steps, handover }, index) => {
        const id = `${route.id}-phase-${index}`;
        return `<section id="${id}" class="phase tone-${index}" aria-labelledby="${id}-title">
      <div class="phase-heading">
        <h2 id="${id}-title">${escapeHtml(title)}</h2>
        <p>${escapeHtml(lead)}</p>
      </div>
      <ol class="chain">${steps.map(id => `<li>${node(route.steps.get(id))}</li>`).join("")}</ol>
    </section>${handover ? `<div class="handover"><span>${escapeHtml(handover)}</span></div>` : ""}`;
    };
    const routeView = (route, isFirst) => `<section data-route="${route.id}"${isFirst ? "" : " hidden"}>
      <header class="hero">
        <h1>${escapeHtml(route.heading)}</h1>
        <p class="example">${escapeHtml(route.example)}</p>
        <p class="answer">${escapeHtml(route.answer)}</p>
      </header>
      <nav class="overview" aria-label="流程分区">${route.phases.map(({ title }, i) =>
          `<a href="#${route.id}-phase-${i}">${escapeHtml(title)}</a>`).join('<span aria-hidden="true">→</span>')}
      </nav>
      <aside class="inspector" aria-label="当前源码位置">
        <div class="inspector-head">
          <strong data-current>当前源码</strong>
          <div class="nav-buttons" aria-label="源码位置">
            <button type="button" aria-label="上一处源码" data-prev>←</button>
            <span data-position></span>
            <button type="button" aria-label="下一处源码" data-next>→</button>
          </div>
        </div>
        <p class="location" data-location role="status">正在定位源码…</p>
        <p class="detail" data-step-detail></p>
      </aside>
      ${route.phases.map((group, i) => phase(route, group, i)).join("")}
      ${route.branches ? `<div class="branches" aria-label="两种去向">${route.branches.map(branch =>
          `<div class="branch ${branch.tone}"><span class="branch-label">${escapeHtml(branch.label)} ↓</span>${
              node(route.steps.get(branch.step))}</div>`).join("")}</div>` : ""}
      ${route.variants?.map(variant => `<section class="variant">
        <h2>${escapeHtml(variant.label)}</h2>
        ${node(route.steps.get(variant.step))}
      </section>`).join("") ?? ""}
      ${route.related ? `<nav class="related" aria-label="专题路线">
        <h2>沿具体例子继续</h2>
        <div>${route.related.map(id => `<button type="button" data-open-route="${id}">${escapeHtml(routes.get(id).title)} <span aria-hidden="true">↗</span></button>`).join("")}</div>
      </nav>` : ""}
    </section>`;
    const ordered = [...routes.values()];
    return `<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="UTF-8">
  <meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src ${view.cspSource}; script-src ${view.cspSource};">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <link rel="stylesheet" href="${asset("flow.css")}">
  <title>DPDK 源码流程</title>
</head>
<body>
  <main>
    <label class="route-picker">
      <span>学习路线</span>
      <select data-route-picker>${ordered.map(route =>
          `<option value="${route.id}">${escapeHtml(route.title)}</option>`).join("")}</select>
    </label>
    ${ordered.map((route, index) => routeView(route, index === 0)).join("")}
  </main>
  <script src="${asset("flow.js")}"></script>
</body>
</html>`;
}

function activate(context) {
    let panel;
    context.subscriptions.push(vscode.window.registerUriHandler({
        handleUri(uri) {
            if (uri.path === "/open")
                return vscode.commands.executeCommand("dpdkLearning.open");
        }
    }));
    context.subscriptions.push(vscode.commands.registerCommand("dpdkLearning.open", async () => {
        if (panel) {
            panel.reveal(vscode.ViewColumn.Two);
            return;
        }
        const folder = await findProject();
        if (!folder) {
            await vscode.window.showWarningMessage("请先在 VS Code 中打开 dpdk-dataplane-platform 文件夹");
            return;
        }
        // Establish the left group first. VS Code can place a second-column panel
        // in the first group if no text editor is open yet.
        if (!vscode.window.visibleTextEditors.some(editor => editor.viewColumn === vscode.ViewColumn.One)) {
            const first = routes.get(routeIndex[0].id).steps.values().next().value;
            const entry = vscode.Uri.joinPath(folder.uri, ...first.file.split("/"));
            const document = await vscode.workspace.openTextDocument(entry);
            await vscode.window.showTextDocument(document, { viewColumn: vscode.ViewColumn.One, preview: false });
        }
        if (panel) {
            panel.reveal(vscode.ViewColumn.Two);
            return;
        }
        const media = vscode.Uri.joinPath(context.extensionUri, "media");
        const view = vscode.window.createWebviewPanel(
            "dpdkLearning.flow", "DPDK 源码流程", vscode.ViewColumn.Two,
            { enableScripts: true, localResourceRoots: [media] });
        panel = view;

        let decoration;
        let queue = Promise.resolve();
        let latest = 0;
        let closed = false;
        const listener = view.webview.onDidReceiveMessage(message => {
            if (message?.kind !== "jump" || !Number.isSafeInteger(message.request))
                return;
            const step = routes.get(message.route)?.steps.get(message.id);
            if (!step)
                return;
            const selection = ++latest;
            queue = queue.then(async () => {
                if (closed || selection !== latest)
                    return;
                try {
                    const uri = vscode.Uri.joinPath(folder.uri, ...step.file.split("/"));
                    const document = await vscode.workspace.openTextDocument(uri);
                    const range = findRange(document, step);
                    if (closed || selection !== latest)
                        return;
                    const editor = await vscode.window.showTextDocument(document, {
                        viewColumn: vscode.ViewColumn.One, preserveFocus: true, preview: false
                    });
                    if (closed || selection !== latest)
                        return;
                    decoration?.dispose();
                    decoration = vscode.window.createTextEditorDecorationType({
                        isWholeLine: true,
                        backgroundColor: new vscode.ThemeColor("editor.findMatchHighlightBackground"),
                        overviewRulerColor: new vscode.ThemeColor("editorOverviewRuler.findMatchForeground"),
                        overviewRulerLane: vscode.OverviewRulerLane.Center
                    });
                    editor.setDecorations(decoration, [range]);
                    editor.revealRange(range, vscode.TextEditorRevealType.InCenter);
                    await view.webview.postMessage({
                        kind: "located", request: message.request, file: step.file,
                        start: range.start.line + 1, end: range.end.line + 1
                    });
                } catch (error) {
                    if (!closed && selection === latest)
                        await view.webview.postMessage({
                            kind: "failed", request: message.request, text: String(error.message ?? error)
                        });
                }
            });
        });
        view.onDidDispose(() => {
            closed = true;
            listener.dispose();
            decoration?.dispose();
            panel = undefined;
        });
        context.subscriptions.push(view);
        view.webview.html = html(view.webview, media);
    }));
}

module.exports = { activate };
