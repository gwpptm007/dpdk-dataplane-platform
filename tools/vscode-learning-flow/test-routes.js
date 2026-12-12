"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { routes, locateSource } = require("./routes.js");

const root = path.resolve(__dirname, "../..");
let checked = 0;
for (const route of routes.values()) {
    const visibleSteps = [
        ...route.phases.flatMap(phase => phase.steps),
        ...(route.branches ?? []).map(branch => branch.step),
        ...(route.variants ?? []).map(variant => variant.step)
    ];
    assert.deepEqual(new Set(visibleSteps), new Set(route.steps.keys()), route.id);
    for (const related of route.related ?? [])
        assert.ok(routes.has(related), `${route.id} refers to missing route ${related}`);
    for (const step of route.steps.values()) {
        const text = fs.readFileSync(path.join(root, step.file), "utf8");
        assert.doesNotThrow(() => locateSource(text, step), `${route.id}/${step.id}: ${step.file}`);
        checked++;
    }
}

const requestRoute = routes.get("durable-request");
const requestPhase = requestRoute.phases.find(phase => phase.title.startsWith("12.1 "));
const requestDecision = ["durable-request-known", "durable-request-watermark", "durable-request-first"];
assert.deepEqual(requestPhase.steps.filter(id => requestDecision.includes(id)), requestDecision);
const store = fs.readFileSync(path.join(root, "lib/control/flow_store.c"), "utf8");
const [known, watermark, first] = requestDecision.map(id => locateSource(store, requestRoute.steps.get(id)));
assert.ok(known.end < watermark.start && watermark.end < first.start);

const executionPhase = requestRoute.phases.find(phase => phase.title.startsWith("12.2 "));
const execution = ["first", "write-file", "accept-error", "create-job", "advance-job", "copy-done", "save-done", "response"]
    .map(step => `durable-request-${step}`);
assert.deepEqual(executionPhase.steps, execution);
const [acceptError, createJob, advanceJob, saveDone] = [2, 3, 4, 6]
    .map(index => locateSource(store, requestRoute.steps.get(execution[index])));
assert.ok(first.end < acceptError.end && acceptError.end < createJob.start && advanceJob.end < saveDone.start);

const requestFollowup = Object.entries({
    "12.3": ["reopen", "restore-rules", "cancel-pending", "save-cancel", "reopen-test", "get"],
    "12.4": ["save-done", "file-sync", "directory-sync", "crash-inject", "crash-check"],
    "12.5": ["lost-response", "build-get", "get", "cli-error", "cli-result", "known", "json-result"],
    "12.6": ["http-wiring", "http-authenticate", "http-create", "http-rule", "http-execute", "json-result", "http-get", "get", "http-status"],
    "12.7": ["timeout-deadline", "timeout-send", "timeout-child", "timeout-reply", "http-get", "get", "http-status"],
    "12.8": ["receipt-limit", "receipt-cycle", "get", "watermark", "http-status", "http-rule-get", "rule-live-get", "rule-generation"],
    "12.9": ["recovery-http-status", "recovery-status", "recovery-http-flush", "recovery-guard", "recovery-flush", "recovery-save", "recovery-workers", "recovery-proof", "http-get", "response"],
    "12.10": ["config-http", "config-lines", "config-temp", "config-cli", "config-wrap", "config-apply", "config-preflight"],
    "12.11": ["config-zero-encoding", "config-candidate", "config-generation", "config-reference", "config-reserve", "config-create", "config-integration"],
    "12.12": ["config-before-apply", "config-adopt", "config-final-save", "config-fail-receipt", "config-cleanup", "config-fault-proof", "config-query"],
    "12.13": ["config-page-http", "config-page-cli", "config-page-daemon", "config-page-revision", "config-page-tables", "config-page-counts", "config-page-json"],
    "12.14": ["config-rule-remove-http", "config-remove-lines", "config-template-reference", "config-count-version", "config-count-reference", "config-reference-test", "config-stage-retired"],
    "12.15": ["config-publish-remove", "config-snapshot-remove", "config-snapshot-retire", "config-worker-quiescent", "config-qsbr", "config-metrics-release", "config-cleanup", "config-count-in-use", "config-readers-test", "config-retry-cleanup"],
    "12.16": ["config-generation", "config-count-recreated", "config-count-http", "config-count-daemon", "config-count-exact", "config-count-query", "config-count-reuse-test"]
});
for (const [section, steps] of requestFollowup) {
    const phase = requestRoute.phases.find(phase => phase.title.startsWith(`${section} `));
    assert.deepEqual(phase.steps, steps.map(step => `durable-request-${step}`));
}

const managedHealth = routes.get("managed-health");
assert.ok(requestRoute.related.includes(managedHealth.id));
const healthPhases = new Map(Object.entries({
    "13.1": ["http-entry", "cli-request", "daemon", "ready-mask", "json", "http-status"],
    "13.2": ["worker-status", "worker-heartbeat", "worker-update", "port-status", "device-poll", "cli-reasons"],
    "13.3": ["local-blockers", "worker-address", "ipv4-preferred", "ipv6-preferred", "address-tested"],
    "13.4": ["store-status", "storage-blockers", "worker-recovery", "repair-guard", "flush", "dirty-test", "recovery-proof"],
    "13.5": ["audit-health", "audit-fields", "audit-after-reply", "audit-writer", "audit-enqueue", "audit-response-test"],
    "13.6": ["audit-reject", "audit-full", "audit-pop", "audit-write-error", "audit-fields", "audit-linux-proof"],
    "13.7": ["connection-cap", "connection-admission", "connection-tls", "connection-timeout", "connection-headers", "connection-body", "connection-close"],
    "13.8": ["shutdown-signal", "shutdown-close", "shutdown-audit", "shutdown-descriptor", "shutdown-unix", "shutdown-test"],
    "13.9": ["listener-arguments", "listener-unix", "listener-unix-mode", "listener-tcp", "listener-daemon-transport", "listener-unix-test"],
    "13.10": ["tls-context", "tls-remote", "connection-tls", "tls-auth-after", "tls-trust-test", "tls-refusal-test"],
    "13.11": ["credentials-load-start", "credentials-file", "credentials-entries", "credentials-authenticate", "credentials-owner-test", "credentials-fifo-test"],
    "13.12": ["reconnect-new-cli", "listener-daemon-transport", "reconnect-no-reply", "reconnect-recover-receipt", "reconnect-query-key", "reconnect-query-store", "reconnect-test"]
}));
for (const [section, steps] of healthPhases) {
    const phase = managedHealth.phases.find(phase => phase.title.startsWith(`${section} `));
    assert.deepEqual(phase.steps, steps.map(step => `managed-health-${step}`));
}

const managedRelease = routes.get("managed-release");
assert.ok(managedHealth.related.includes(managedRelease.id));
const releasePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.1 "));
assert.deepEqual(releasePhase.steps, ["instance-paths", "directory", "upgrade-order", "daemon-exec", "probe-cli",
    "probe-ready", "select", "gateway-config", "gateway-cli"].map(step => `managed-release-${step}`));
const preflightPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.2 "));
assert.deepEqual(preflightPhase.steps, ["preflight-copy", "preflight-tool", "preflight-lock", "preflight-replay",
    "preflight-before-stop", "preflight-after-stop", "preflight-test"].map(step => `managed-release-${step}`));
const stopPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.3 "));
assert.deepEqual(stopPhase.steps, ["stop-record", "stop-status", "stop-identity", "stop-pidfd", "stop-wait",
    "stop-supervise", "stop-receipt", "stop-reuse-test"].map(step => `managed-release-${step}`));
const cleanupPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.4 "));
assert.deepEqual(cleanupPhase.steps, ["socket-register", "socket-dead", "socket-identity", "socket-probe",
    "socket-unlink", "socket-live-test"].map(step => `managed-release-${step}`));
const launchPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.5 "));
assert.deepEqual(launchPhase.steps, ["launch-intent", "launch-supervisor", "launch-verify-intent", "launch-exec",
    "launch-match-record", "socket-register", "launch-switch", "launch-late-test"].map(step => `managed-release-${step}`));
const recoveryPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.6 "));
assert.deepEqual(recoveryPhase.steps, ["recover-record", "recover-candidate", "recover-keep-old", "recover-restart-old",
    "recover-committed", "recover-candidate-test", "recover-policy-test"].map(step => `managed-release-${step}`));
const rollingPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.7 "));
assert.deepEqual(rollingPhase.steps, ["rolling-input", "rolling-locks", "rolling-status", "rolling-threshold",
    "rolling-upgrade", "rolling-gate-test"].map(step => `managed-release-${step}`));
const bundlePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.8 "));
assert.deepEqual(bundlePhase.steps, ["bundle-install-input", "bundle-pack-digests", "bundle-expected-digest",
    "bundle-members", "bundle-manifest", "bundle-return", "bundle-member-test"].map(step => `managed-release-${step}`));
const installPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.9 "));
assert.deepEqual(installPhase.steps, ["install-lock", "bundle-install-input", "install-present", "install-verify-existing",
    "install-temp", "install-publish", "install-test"].map(step => `managed-release-${step}`));
const reproducePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.10 "));
assert.deepEqual(reproducePhase.steps, ["reproduce-directories", "reproduce-compile", "reproduce-build-checks",
    "reproduce-report", "reproduce-test"].map(step => `managed-release-${step}`));
const buildPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.11 "));
assert.deepEqual(buildPhase.steps, ["build-environment", "build-options", "build-toolchain"].map(step => `managed-release-${step}`));
const sourcePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.12 "));
assert.deepEqual(sourcePhase.steps, ["source-select", "source-normalize", "source-tar", "source-report-digests",
    "source-archive-test"].map(step => `managed-release-${step}`));
const lifecyclePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.13 "));
assert.deepEqual(lifecyclePhase.steps, ["variants", "package-pair", "policy", "healthy", "failed"]
    .map(step => `managed-release-lifecycle-${step}`));
const interruptionPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.14 "));
assert.deepEqual(interruptionPhase.steps, ["interrupt-controller", "finish-switch", "rolling-result", "restart-daemon"]
    .map(step => `managed-release-lifecycle-${step}`));
const tapPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.15 "));
assert.deepEqual(tapPhase.steps, ["tap-setup", "tap-assertions", "tap-counts"]
    .map(step => `managed-release-lifecycle-${step}`));
const reportPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.16 "));
assert.deepEqual(reportPhase.steps, ["source", "steps-and-binaries", "packet-counts", "release-scope", "release-scope-test"]
    .map(step => `managed-release-evidence-${step}`));
const tapMatchPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.17 "));
assert.deepEqual(tapMatchPhase.steps, ["build-matrix", "match-tap", "match-package", "tap-test"]
    .map(step => `managed-release-evidence-${step}`));
const reproReportPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.18 "));
assert.deepEqual(reproReportPhase.steps, ["repro-source", "repro-binaries", "repro-metadata", "repro-test"]
    .map(step => `managed-release-evidence-${step}`));
const rawPerformancePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.19 "));
assert.deepEqual(rawPerformancePhase.steps, ["input", "queue-median", "control-median", "report-test"]
    .map(step => `managed-release-performance-${step}`));
const performanceGatesPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.20 "));
assert.deepEqual(performanceGatesPhase.steps, ["delegate-m4", "contract", "control-gates", "coverage", "all-gates-test"]
    .map(step => `managed-release-performance-${step}`));
const softwareReportPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.21 "));
assert.deepEqual(softwareReportPhase.steps, ["initial", "inputs", "complete", "final", "test"]
    .map(step => `managed-release-software-report-${step}`));
const profilePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.22 "));
assert.deepEqual(profilePhase.steps, ["command-order", "command-results", "compile-identity", "baseline"]
    .map(step => `managed-release-profile-${step}`));
const unitEvidencePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.23 "));
assert.deepEqual(unitEvidencePhase.steps, ["unit-log", "unit-results", "sanitizer-logs", "unit-inventory-test", "unit-output-test"]
    .map(step => `managed-release-profile-${step}`));
const profileIdentityPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.24 "));
assert.deepEqual(profileIdentityPhase.steps, ["rehash", "validate-identity", "child-evidence", "restart-evidence", "identity-test"]
    .map(step => `managed-release-profile-${step}`));
const restartPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.25 "));
assert.deepEqual(restartPhase.steps, ["launch", "open", "swap-rules", "traffic", "exit", "report"]
    .map(step => `managed-release-restart-${step}`));
const batchUpdatePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.26 "));
assert.deepEqual(batchUpdatePhase.steps,
    ["expected", "submit", "admit", "versions", "handle", "wait", "changes", "snapshot", "exchange"]
        .map(step => `managed-release-batch-${step}`));
const stateSavePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.27 "));
assert.deepEqual(stateSavePhase.steps,
    ["poll", "revision", "snapshot", "sync", "saved", "worker", "fault-test", "repair"]
        .map(step => `managed-release-save-${step}`));
const replayPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.28 "));
assert.deepEqual(replayPhase.steps,
    ["load", "decode", "begin", "queue", "keep", "record", "finish", "fresh-count", "verify"]
        .map(step => `managed-release-replay-${step}`));
const failedReplayPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.29 "));
assert.deepEqual(failedReplayPhase.steps,
    ["fixture", "inject", "cleanup", "batch", "previous", "outcome", "retry", "proof"]
        .map(step => `managed-release-replay-fail-${step}`));
const writerLockPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.30 "));
assert.deepEqual(writerLockPhase.steps,
    ["store", "acquire", "identity", "rename", "save", "release", "contender", "busy"]
        .map(step => `managed-release-lock-${step}`));
const stateDecodePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.31 "));
assert.deepEqual(stateDecodePhase.steps,
    ["open", "read", "header", "crc", "rules", "compare", "mutated", "invalid"]
        .map(step => `managed-release-decode-${step}`));
const stateFormatPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.32 "));
assert.deepEqual(stateFormatPhase.steps,
    ["header", "write", "routing", "conntrack", "nd6", "requests", "legacy", "skip", "coexist"]
        .map(step => `managed-release-format-${step}`));
const ruleRecordPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.33 "));
assert.deepEqual(ruleRecordPhase.steps,
    ["entry", "example", "wire", "size", "encoder", "header", "udp", "mark", "read", "decoder", "restore", "unused", "proof"]
        .map(step => `managed-release-record-${step}`));
const templatePhase = managedRelease.phases.find(phase => phase.title.startsWith("14.34 "));
assert.deepEqual(templatePhase.steps,
    ["decode", "tables", "example", "sample", "entry", "lookup", "guard", "copy", "ports", "actions",
        "equal", "mask", "proof", "count"].map(step => `managed-release-template-${step}`));
const capacityPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.35 "));
assert.deepEqual(capacityPhase.steps,
    ["count", "pair", "config", "limits", "required", "window", "tickets", "owner", "flow", "quotas",
        "fixture", "short", "decode"].map(step => `managed-release-capacity-${step}`));
const routingPhase = managedRelease.phases.find(phase => phase.title.startsWith("14.36 "));
assert.deepEqual(routingPhase.steps,
    ["branch", "ports", "exits", "records", "probe", "compile", "ipv4", "ipv6", "install", "open",
        "before", "read", "input", "match", "after", "test", "restart"].map(step => `managed-release-routing-${step}`));
const restoreChecks = [
    ["14.37", "nat", ["start", "ports", "example", "enabled", "capacity", "match", "snat-test", "bad", "version"]],
    ["14.38", "local", ["start", "ipv6", "vlan", "nd", "v4", "policy", "arp", "bad"]],
    ["14.39", "receipt", ["start", "reserve", "structure", "clients", "fields", "pair", "decode", "cancel"]]
];
let previousPhase = routingPhase;
for (const [section, group, steps] of restoreChecks) {
    const phase = managedRelease.phases.find(item => item.title.startsWith(section + " "));
    assert.equal(previousPhase.handover, phase.title);
    assert.deepEqual(phase.steps, steps.map(step => `managed-release-${group}-${step}`));
    previousPhase = phase;
}
const udpReview = routes.get("project-review");
const restartReviewPhase = udpReview.phases.find(phase => phase.title.startsWith("7.2 "));
assert.deepEqual(restartReviewPhase.steps, ["cli-actions", "count-action", "store-load", "worker-result"]
    .map(step => `review-restart-${step}`));
assert.ok(managedRelease.related.includes(udpReview.id));
assert.ok(udpReview.related.includes(managedRelease.id));

const packetLifecycle = routes.get("packet-lifecycle");
assert.equal(restartReviewPhase.handover, packetLifecycle.title);
assert.equal(previousPhase.handover, packetLifecycle.title);
for (const source of [udpReview, managedRelease])
    assert.ok(source.related.includes(packetLifecycle.id) && packetLifecycle.related.includes(source.id));
const lifecycleStages = [
    ["start", "eal mode init pair rx shared socket submit launch running"],
    ["rule", "args actions client poll recv apply plan commit publish"],
    ["batch", "rx parse decide pipeline read count drop free pair queue"],
    ["tx", "flush send tail stats"],
    ["stop", "safe main request return wait clean pool"]
];
assert.deepEqual(packetLifecycle.phases.map(phase => phase.steps),
    lifecycleStages.map(([stage, keys]) => keys.split(" ").map(key => `run73-${stage}-${key}`)));

const rxBuffer = routes.get("rx-buffer");
assert.equal(packetLifecycle.phases.at(-1).handover, rxBuffer.title);
for (const source of [packetLifecycle, routes.get("packet"), routes.get("architecture")])
    assert.ok(source.related.includes(rxBuffer.id) && rxBuffer.related.includes(source.id));
const rxStages = [
    ["call", "input size worker devices"],
    ["pool", "socket create pass plan request adjust setup"],
    ["give", "start poll burst stock"],
    ["read", "return limit chain policy next"]
];
assert.deepEqual(rxBuffer.phases.map(phase => phase.steps),
    rxStages.map(([stage, keys]) => keys.split(" ").map(key => `rx15-${stage}-${key}`)));
assert.equal(rxBuffer.steps.get("rx15-give-stock").file, "docs/dpdk/reader/lesson.js");
assert.equal(rxBuffer.steps.get("rx15-give-burst").start, packetLifecycle.steps.get("run73-batch-rx").start);
assert.equal(rxBuffer.steps.get("rx15-read-next").start, packetLifecycle.steps.get("run73-tx-send").start);

const txPoolRss = routes.get("tx-pool-rss");
for (const source of [rxBuffer, packetLifecycle, routes.get("packet"), routes.get("architecture")])
    assert.ok(source.related.includes(txPoolRss.id) && txPoolRss.related.includes(source.id));
const ioStages = [
    ["tx", "array pass before burst bytes tail return"],
    ["pool", "cap share fill guard count"],
    ["numa", "port call cap score best queue run"],
    ["rss", "limit mask mode config index worker rx"],
    ["check", "count setup poll flow hash result"]
];
let handover = rxBuffer.phases.at(-1).handover;
for (const [i, [stage, keys]] of ioStages.entries()) {
    const phase = txPoolRss.phases[i];
    assert.equal(handover, phase.title);
    assert.ok(phase.title.startsWith(`15.${i + 2} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `io15-${stage}-${key}`));
    handover = phase.handover;
}
assert.equal(txPoolRss.phases.length, ioStages.length);
assert.equal(txPoolRss.steps.get("io15-tx-burst").start, rxBuffer.steps.get("rx15-read-next").start);
assert.equal(txPoolRss.steps.get("io15-rss-rx").start, rxBuffer.steps.get("rx15-give-burst").start);
assert.equal(txPoolRss.steps.get("io15-tx-return").file, "docs/dpdk/reader/tx-lesson.js");
assert.equal(txPoolRss.steps.get("io15-rss-index").file, "docs/learning/queue-map.js");
assert.equal(txPoolRss.steps.get("io15-check-result").file, "tests/integration/rss_receive.c");

const burstCost = routes.get("burst-cost");
for (const source of [txPoolRss, routes.get("packet-stats"), routes.get("packet"), routes.get("architecture")])
    assert.ok(source.related.includes(burstCost.id) && burstCost.related.includes(source.id));
const burstStages = [
    ["rx", "port limit call empty arrival"],
    ["work", "loop rule array egress none compare"],
    ["rule", "local enter kind merge full flush boundary"],
    ["cache", "port fields write private align"],
    ["read", "total query sample check time"],
    ["lab", "input work compare publish timer verify samples result"]
];
assert.equal(burstCost.phases.length, burstStages.length);
for (const [i, [stage, keys]] of burstStages.entries()) {
    const phase = burstCost.phases[i];
    const previous = i ? burstCost.phases[i - 1] : txPoolRss.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`16.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `perf16-${stage}-${key}`));
}
assert.equal(burstCost.steps.get("perf16-rx-call").start, txPoolRss.steps.get("io15-rss-rx").start);
assert.equal(burstCost.steps.get("perf16-rule-boundary").start, "dppd_software_count_batch_flush(&rule_counts);");
assert.ok(burstCost.phases.at(-1).steps.every(id => burstCost.steps.get(id).file.startsWith("docs/learning/labs/")));

const countDebug = routes.get("count-debug");
for (const source of [burstCost, routes.get("hardware-rules"), routes.get("architecture")])
    assert.ok(source.related.includes(countDebug.id) && countDebug.related.includes(source.id));
const debugStages = [
    ["entry", "end mid old main"],
    ["input", "limit setup rule call fill query"],
    ["check", "repeat action merge new flush verify empty"],
    ["fault", "copy state end stop"],
    ["gdb", "line repeat stack current early"],
    ["proof", "base run log limit native next"]
];
assert.equal(countDebug.phases.length, debugStages.length);
for (const [i, [stage, keys]] of debugStages.entries()) {
    const phase = countDebug.phases[i];
    const previous = i ? countDebug.phases[i - 1] : burstCost.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`17.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `dbg17-${stage}-${key}`));
}
assert.equal(countDebug.steps.get("dbg17-entry-end").start, burstCost.steps.get("perf16-rule-boundary").start);
assert.equal(countDebug.steps.get("dbg17-check-merge").start, burstCost.steps.get("perf16-rule-merge").start);
const countTest = fs.readFileSync(path.join(root, "tests/unit/test_software_count_batch.c"), "utf8");
const repeat = locateSource(countTest, countDebug.steps.get("dbg17-check-repeat"));
assert.equal(countDebug.steps.get("dbg17-fault-stop").start,
    `boundary-early exit=77 line ${repeat.start + 2}: batch.count == capacity`);

const flowQuery = routes.get("flow-query");
for (const source of [countDebug, routes.get("transfer"), routes.get("hardware-rules"), routes.get("architecture")])
    assert.ok(source.related.includes(flowQuery.id) && flowQuery.related.includes(source.id));
const queryStages = [
    ["ask", "cmd service version branch fake"],
    ["handle", "find fields action create ready"],
    ["pmd", "callback custom enter driver"],
    ["valid", "return output input error demo"],
    ["lab", "link mock compile break missing full"],
    ["card", "port action flags plan limit"],
    ["proof", "sample pcap delta input log"],
    ["live", "before frames pause after wait scope"]
];
assert.equal(flowQuery.phases.length, queryStages.length);
for (const [i, [stage, keys]] of queryStages.entries()) {
    const phase = flowQuery.phases[i];
    const previous = i ? flowQuery.phases[i - 1] : countDebug.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`18.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `off18-${stage}-${key}`));
}
assert.equal(flowQuery.steps.get("off18-ask-branch").start, countDebug.steps.get("dbg17-proof-next").start);
assert.equal(flowQuery.steps.get("off18-handle-ready").end, flowQuery.steps.get("off18-pmd-enter").start);
const querySource = fs.readFileSync(path.join(root, "lib/offload/rte_flow.c"), "utf8");
const call = locateSource(querySource, flowQuery.steps.get("off18-pmd-driver"));
const output = locateSource(querySource, flowQuery.steps.get("off18-valid-return"));
assert.ok(call.end < output.start);
assert.match(querySource.split(/\r?\n/).slice(call.start, call.end + 1).join("\n"), /rc = rte_flow_query\(/);

const transferReview = routes.get("transfer-review");
for (const source of [flowQuery, routes.get("transfer"), routes.get("architecture")])
    assert.ok(source.related.includes(transferReview.id) && transferReview.related.includes(source.id));
const reviewStages = [
    ["entry", "main reset plan install"],
    ["ports", "default unknown role source action domain"],
    ["apply", "version check split batch create fake"],
    ["version", "assign record return wrong check log"],
    ["handle", "expected query locate call actual assert log"],
    ["reject", "template domain driver return memory disk"],
    ["lab", "build break log guards proof next"]
];
assert.equal(transferReview.phases.length, reviewStages.length);
for (const [i, [stage, keys]] of reviewStages.entries()) {
    const phase = transferReview.phases[i];
    const previous = i ? transferReview.phases[i - 1] : flowQuery.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`19.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `tr19-${stage}-${key}`));
}
assert.equal(transferReview.steps.get("tr19-version-wrong").end, "assert(fake.queries == 0);");
assert.equal(transferReview.steps.get("tr19-handle-assert").start, "assert(fake.last_query_flow == handles[i].flow);");
assert.equal(transferReview.steps.get("tr19-lab-next").start, "static void failures(void)");

const transferRollback = routes.get("transfer-rollback");
for (const source of [transferReview, routes.get("transfer"), routes.get("architecture")])
    assert.ok(source.related.includes(transferRollback.id) && transferRollback.related.includes(source.id));
const rollbackStages = [
    ["case", "start mode request counter diff"],
    ["validate", "request batch run loop driver stop log"],
    ["commit", "prepare slot create error reverse token"],
    ["remove", "callback state driver slot proof"],
    ["error", "rollback observe isolate test trace"],
    ["residual", "record status handle plan gate log"],
    ["retry", "test server call guard walk result proof process"],
    ["trace", "scope observe check final next"]
];
assert.equal(transferRollback.phases.length, rollbackStages.length);
for (const [i, [stage, keys]] of rollbackStages.entries()) {
    const phase = transferRollback.phases[i];
    const previous = i ? transferRollback.phases[i - 1] : transferReview.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`20.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `rb20-${stage}-${key}`));
}
assert.equal(transferRollback.steps.get("rb20-case-start").start, transferReview.steps.get("tr19-lab-next").start);
assert.match(transferRollback.steps.get("rb20-remove-proof").start, /rollback id=101 installed=0 has_flow=0/);
assert.match(transferRollback.steps.get("rb20-error-trace").start, /error=-ENOSPC rollback_error=-EBUSY/);
assert.match(transferRollback.steps.get("rb20-trace-final").end, /retry rc=-EALREADY removed=2/);

const processReplay = routes.get("process-replay");
for (const source of [transferRollback, routes.get("lifecycle"), routes.get("architecture")])
    assert.ok(source.related.includes(processReplay.id) && processReplay.related.includes(source.id));
const replayStages = [
    ["pair", "loop file driver first second"],
    ["versions", "add policy old send enter build"],
    ["create", "mode four undo delete stop proof"],
    ["delete", "old undo restore fifth event"],
    ["stop", "publish state poll main signal wait health blocked"],
    ["retry", "first scan three one status exit code"],
    ["restore", "path enter read plan install ready proof"],
    ["lab", "process fault file replay damage length record next"]
];
assert.equal(processReplay.phases.length, replayStages.length);
for (const [i, [stage, keys]] of replayStages.entries()) {
    const phase = processReplay.phases[i];
    const previous = i ? processReplay.phases[i - 1] : transferRollback.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`21.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `rp21-${stage}-${key}`));
}
assert.equal(processReplay.steps.get("rp21-pair-loop").start, transferRollback.steps.get("rb20-trace-next").start);
assert.match(processReplay.steps.get("rp21-create-proof").end, /residual=3 last_error=-EFAULT/);
assert.match(processReplay.steps.get("rp21-delete-fifth").end, /residual=1 last_error=-EIO/);
assert.match(processReplay.steps.get("rp21-lab-record").start, /-EBADMSG records=0 create_calls=0/);
assert.match(processReplay.steps.get("rp21-lab-next").start, /replay-rollback/);

const startupIsolation = routes.get("startup-isolation");
for (const source of [processReplay, routes.get("lifecycle"), routes.get("architecture")])
    assert.ok(source.related.includes(startupIsolation.id) && startupIsolation.related.includes(source.id));
const isolationStages = [
    ["entry", "main file start save fault last"],
    ["restore", "call track load run create reverse remove fail"],
    ["count", "cleanup table path enabled object"],
    ["loop", "gate open branch poll skip compare"],
    ["check", "health workers summary detail errors filter block"],
    ["retry", "request scan state first second proof"],
    ["resume", "ok ready count version history"],
    ["lab", "phases snapshot phaserc block twice history next"]
];
assert.equal(startupIsolation.phases.length, isolationStages.length);
for (const [i, [stage, keys]] of isolationStages.entries()) {
    const phase = startupIsolation.phases[i];
    const previous = i ? startupIsolation.phases[i - 1] : processReplay.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`22.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `iso22-${stage}-${key}`));
}
assert.equal(startupIsolation.steps.get("iso22-entry-main").start, processReplay.steps.get("rp21-lab-next").start);
assert.match(startupIsolation.steps.get("iso22-restore-fail").end, /EFAULT/);
assert.match(startupIsolation.steps.get("iso22-count-object").start, /700.*-ENOENT/);
assert.match(startupIsolation.steps.get("iso22-loop-skip").end, /dppd_runtime_start/);
assert.match(startupIsolation.steps.get("iso22-retry-second").start, /restart-required/);
assert.match(startupIsolation.steps.get("iso22-retry-proof").end, /exit=1 live=0 snapshot=unchanged/);
assert.match(startupIsolation.steps.get("iso22-resume-ok").end, /READY records=2 live=2 history=0/);
assert.match(startupIsolation.steps.get("iso22-lab-next").start, /crashed.log/);

const sharedRecovery = routes.get("shared-recovery");
for (const source of [startupIsolation, routes.get("hardware-rules"), routes.get("architecture")])
    assert.ok(source.related.includes(sharedRecovery.id) && sharedRecovery.related.includes(source.id));
const sharedRecoveryStages = [
    ["entry", "main files driver object next"],
    ["version", "first args server allocate delete disk return"],
    ["files", "bind before port id intent sync call finish spec"],
    ["gate", "lock write count branch skip test"],
    ["plan", "fields query call class result proof"],
    ["ack", "pre current clear proof replay new list"],
    ["failure", "begin driver guard exit test restart"],
    ["lab", "script exit bytes record next"]
];
assert.equal(sharedRecovery.phases.length, sharedRecoveryStages.length);
for (const [i, [stage, keys]] of sharedRecoveryStages.entries()) {
    const phase = sharedRecovery.phases[i];
    const previous = i ? sharedRecovery.phases[i - 1] : startupIsolation.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`23.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `sc23-${stage}-${key}`));
}
assert.equal(sharedRecovery.steps.get("sc23-entry-main").start, startupIsolation.steps.get("iso22-lab-next").start);
assert.match(sharedRecovery.steps.get("sc23-files-call").start, /api.shared_count_create/);
assert.match(sharedRecovery.steps.get("sc23-gate-branch").start, /recovery_guard.record.count != 0/);
assert.match(sharedRecovery.steps.get("sc23-plan-proof").end, /DPPD_PLAN_INDIRECT_OBJECT/);
assert.match(sharedRecovery.steps.get("sc23-ack-proof").start, /requested=7 current=8 rc=-ESTALE/);
assert.match(sharedRecovery.steps.get("sc23-failure-test").start, /-ENOSPC && live == 0/);
assert.match(sharedRecovery.steps.get("sc23-lab-record").end, /open writable=yes attempts=0/);
assert.match(sharedRecovery.steps.get("sc23-lab-next").start, /-ENOSPC/);

const sharedRetry = routes.get("shared-retry");
for (const source of [sharedRecovery, routes.get("hardware-rules"), routes.get("architecture")])
    assert.ok(source.related.includes(sharedRetry.id) && sharedRetry.related.includes(source.id));
const sharedRetryStages = [
    ["entry", "first config sequence baseline base"],
    ["retry", "bind driver intent absent find live proof"],
    ["refs", "rules batch bind validate match prepare add commit"],
    ["journal", "callback send latest allow fail two"],
    ["busy", "remove version dec veto proof"],
    ["slots", "change id free number test proof"],
    ["clean", "test order index slot confirm reopen"],
    ["lab", "build include run observe result next"]
];
assert.equal(sharedRetry.phases.length, sharedRetryStages.length);
for (const [i, [stage, keys]] of sharedRetryStages.entries()) {
    const phase = sharedRetry.phases[i];
    const previous = i ? sharedRetry.phases[i - 1] : sharedRecovery.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`24.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `sr24-${stage}-${key}`));
}
assert.equal(sharedRetry.steps.get("sr24-entry-first").start, sharedRecovery.steps.get("sc23-lab-next").start);
assert.match(sharedRetry.steps.get("sr24-retry-proof").start, /-ENOSPC object=absent/);
assert.match(sharedRetry.steps.get("sr24-refs-add").end, /\+\+references\[action\]->references/);
assert.match(sharedRetry.steps.get("sr24-busy-remove").end, /destroys == 0/);
assert.match(sharedRetry.steps.get("sr24-slots-test").start, /baseline_attempt \+ 5/);
assert.match(sharedRetry.steps.get("sr24-clean-reopen").end, /recovery_guard_acknowledge/);
assert.match(sharedRetry.steps.get("sr24-lab-result").start, /order=FFFS/);
assert.match(sharedRetry.steps.get("sr24-lab-result").end, /slots=0 last_attempt=7/);
assert.match(sharedRetry.steps.get("sr24-lab-next").start, /fail_intent = mode == 0/);

const sharedFaults = routes.get("shared-faults");
for (const source of [sharedRetry, routes.get("hardware-rules"), routes.get("architecture")])
    assert.ok(source.related.includes(sharedFaults.id) && sharedFaults.related.includes(source.id));
const sharedFaultStages = [
    ["entry", "first main bind driver proof"],
    ["slot", "result none keep query fini"],
    ["missing", "switch log reject proof local"],
    ["busy", "before attempt copy clear proof"],
    ["sync", "hooks before skipped create types remove"],
    ["memory", "save inject zero block one six"],
    ["clean", "test removed gate empty ack"],
    ["lab", "run include driver wrap gdb next"]
];
assert.equal(sharedFaults.phases.length, sharedFaultStages.length);
for (const [i, [stage, keys]] of sharedFaultStages.entries()) {
    const phase = sharedFaults.phases[i];
    const previous = i ? sharedFaults.phases[i - 1] : sharedRetry.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`25.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `sf25-${stage}-${key}`));
}
assert.equal(sharedFaults.steps.get("sf25-entry-first").start, sharedRetry.steps.get("sr24-lab-next").start);
assert.match(sharedFaults.steps.get("sf25-entry-proof").start, /mode=2 driver=-ENOSPC handle=no/);
assert.match(sharedFaults.steps.get("sf25-entry-proof").end, /create rc=-EUCLEAN objects=1/);
assert.match(sharedFaults.steps.get("sf25-slot-none").start, /next.opaque == NULL/);
assert.match(sharedFaults.steps.get("sf25-missing-proof").start, /mode=4 driver=0 handle=no/);
assert.match(sharedFaults.steps.get("sf25-busy-copy").start, /next = object->handle/);
assert.match(sharedFaults.steps.get("sf25-sync-types").end, /after_shared_remove/);
assert.match(sharedFaults.steps.get("sf25-memory-six").start, /mode=6 driver=0 handle=yes/);
assert.match(sharedFaults.steps.get("sf25-clean-test").end, /mode == 3 \|\| mode == 5/);
assert.match(sharedFaults.steps.get("sf25-lab-gdb").start, /__wrap_fsync/);
assert.match(sharedFaults.steps.get("sf25-lab-next").start, /build_request/);

const udpPath = routes.get("udp-path");
for (const source of [sharedFaults, routes.get("architecture"), routes.get("project-review")])
    assert.ok(source.related.includes(udpPath.id) && udpPath.related.includes(source.id));
const udpStages = [
    ["start", "first cases shape scope"],
    ["request", "acl filter order send recv apply"],
    ["plan", "version cpu driver validate mock again"],
    ["packet", "table wild publish rx parse frame active select"],
    ["count", "act batch drop stats free flush observe proof"],
    ["device", "install action create where query fake proof"],
    ["update", "compare remove two stale status delete proof"],
    ["lab", "build parser gdb error next"]
];
assert.equal(udpPath.phases.length, udpStages.length);
for (const [i, [stage, keys]] of udpStages.entries()) {
    const phase = udpPath.phases[i];
    const previous = i ? udpPath.phases[i - 1] : sharedFaults.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`26.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `udp26-${stage}-${key}`));
}
assert.equal(udpPath.steps.get("udp26-start-first").start, sharedFaults.steps.get("sf25-lab-next").start);
assert.match(udpPath.steps.get("udp26-request-apply").start, /DPPD_MANAGEMENT_RULE_APPLY/);
assert.match(udpPath.steps.get("udp26-plan-mock").end, /-ENOTSUP/);
assert.match(udpPath.steps.get("udp26-packet-active").end, /atomic_load_explicit/);
assert.match(udpPath.steps.get("udp26-count-proof").end, /hits=1 bytes=64/);
assert.match(udpPath.steps.get("udp26-device-proof").end, /hits=7 bytes=448/);
assert.match(udpPath.steps.get("udp26-update-stale").end, /-ESTALE/);
assert.match(udpPath.steps.get("udp26-update-two").start, /20\/2 live=2/);
assert.match(udpPath.steps.get("udp26-lab-next").start, /dppctl: request failed/);

const countError = routes.get("count-error");
for (const source of [udpPath, routes.get("architecture"), routes.get("count-debug")])
    assert.ok(source.related.includes(countError.id) && countError.related.includes(source.id));
const countStages = [
    ["start", "first update input output"],
    ["args", "argv query any send"],
    ["server", "receive dispatch compare result reply"],
    ["text", "transport json format condition hint"],
    ["status", "command query print proof zero"],
    ["gdb", "build socket once break runs proof"],
    ["check", "matrix capture first compare json"],
    ["native", "target case change fail current next"]
];
assert.equal(countError.phases.length, countStages.length);
for (const [i, [stage, keys]] of countStages.entries()) {
    const phase = countError.phases[i];
    const previous = i ? countError.phases[i - 1] : udpPath.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`27.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `ce27-${stage}-${key}`));
}
assert.equal(countError.steps.get("ce27-start-first").start, udpPath.steps.get("udp26-lab-next").start);
assert.match(countError.steps.get("ce27-server-compare").end, /-ESTALE/);
assert.match(countError.steps.get("ce27-text-condition").start, /RULE_COUNT_QUERY.*-ESTALE/);
assert.match(countError.steps.get("ce27-text-hint").end, /same --socket path/);
assert.match(countError.steps.get("ce27-native-fail").end, /stale == failure \+ hint/);
const countTrace = JSON.parse(countError.steps.get("ce27-start-output").start);
assert.equal(countTrace.exit, 1);
assert.equal(countTrace.stdout, "");
assert.match(countTrace.stderr, /expected_generation=1.*rule-status 20/);
assert.equal(JSON.parse(countError.steps.get("ce27-check-json").start).stderr, "");
assert.match(countError.steps.get("ce27-native-next").start, /rc = exchange/);

const linuxDebug = routes.get("linux-debug");
for (const source of [countError, routes.get("architecture"), routes.get("lifecycle")])
    assert.ok(source.related.includes(linuxDebug.id) && linuxDebug.related.includes(source.id));
const linuxStages = [
    ["entry", "first directory daemon client"],
    ["build", "require core dep daemon client select debug"],
    ["boot", "cpu ports args parse listen ready"],
    ["send", "route header connect write read"],
    ["serve", "loop accept wait recv header count stale result return"],
    ["stop", "script pair before header transport status hint repeat id log"],
    ["verify", "initial zero update old current action log"],
    ["memory", "stop replay log release create next"]
];
assert.equal(linuxDebug.phases.length, linuxStages.length);
for (const [i, [stage, keys]] of linuxStages.entries()) {
    const phase = linuxDebug.phases[i];
    const previous = i ? linuxDebug.phases[i - 1] : countError.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`28.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `ld28-${stage}-${key}`));
}
assert.equal(linuxDebug.steps.get("ld28-entry-first").start, countError.steps.get("ce27-native-next").start);
assert.match(linuxDebug.steps.get("ld28-build-dep").start, /dppd_core_dep/);
assert.match(linuxDebug.steps.get("ld28-boot-ports").end, /ring/);
assert.match(linuxDebug.steps.get("ld28-send-write").start, /send\(fd, request/);
assert.match(linuxDebug.steps.get("ld28-serve-recv").end, /dppd_management_handle/);
assert.match(linuxDebug.steps.get("ld28-serve-stale").end, /-ESTALE/);
assert.match(linuxDebug.steps.get("ld28-stop-script").start, /server = debugger/);
assert.match(linuxDebug.steps.get("ld28-stop-pair").start, /command = debugger/);
assert.match(linuxDebug.steps.get("ld28-stop-log").end, /count exit=1/);
assert.match(linuxDebug.steps.get("ld28-verify-log").end, /rule_status-exit=0/);
assert.match(linuxDebug.steps.get("ld28-memory-log").end, /gdb-exit=0/);
assert.match(linuxDebug.steps.get("ld28-verify-action").end, /-ENODATA/);
assert.match(linuxDebug.steps.get("ld28-memory-release").end, /rte_mempool_free/);
assert.equal(linuxDebug.steps.get("ld28-memory-next").start, routes.get("lifecycle").steps.get("eal").start);

const memoryDma = routes.get("memory-dma");
for (const source of [linuxDebug, routes.get("rx-buffer"), routes.get("tx-pool-rss"), routes.get("architecture")])
    assert.ok(source.related.includes(memoryDma.id) && memoryDma.related.includes(source.id));
const memoryStages = [
    ["size", "first command parse default count buffer"],
    ["page", "host mode eal segment map check"],
    ["pool", "entry devices fields node order reuse pass fixture model verify"],
    ["layout", "packet alloc size room"],
    ["move", "append prepend bounds read"],
    ["addr", "mode base offset limit"],
    ["free", "ring queued dequeue return compare send drain check destroy file"],
    ["queue", "prepare desc setup ring inject next"]
];
assert.equal(memoryDma.phases.length, memoryStages.length);
for (const [i, [stage, keys]] of memoryStages.entries()) {
    const phase = memoryDma.phases[i];
    const previous = i ? memoryDma.phases[i - 1] : linuxDebug.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`29.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `mem29-${stage}-${key}`));
}
assert.equal(memoryDma.steps.get("mem29-size-first").start, linuxDebug.steps.get("ld28-memory-next").start);
assert.match(memoryDma.steps.get("mem29-size-buffer").end, /RTE_MBUF_DEFAULT_BUF_SIZE/);
assert.match(memoryDma.steps.get("mem29-page-mode").start, /--huge-dir.*--no-huge/);
assert.match(memoryDma.steps.get("mem29-page-segment").end, /hugepage_sz.*kernel_page_kb/);
assert.match(memoryDma.steps.get("mem29-pool-reuse").end, /dppd_mbuf_s%d/);
assert.match(memoryDma.steps.get("mem29-layout-alloc").start, /rte_pktmbuf_alloc/);
assert.match(memoryDma.steps.get("mem29-move-prepend").start, /rte_pktmbuf_prepend/);
assert.match(memoryDma.steps.get("mem29-addr-offset").end, /rte_mem_virt2iova/);
assert.match(memoryDma.steps.get("mem29-free-return").start, /rte_pktmbuf_free/);
assert.match(memoryDma.steps.get("mem29-free-send").end, /packets \+ sent/);
assert.match(memoryDma.steps.get("mem29-queue-setup").start, /rte_eth_rx_queue_setup.*pool/);
assert.equal(memoryDma.steps.get("mem29-queue-next").start, routes.get("packet-lifecycle").steps.get("run73-batch-rx").start);

const pmdIO = routes.get("pmd-io");
for (const source of [memoryDma, routes.get("rx-buffer"), routes.get("tx-pool-rss"), routes.get("architecture")])
    assert.ok(source.related.includes(pmdIO.id) && pmdIO.related.includes(source.id));
const pmdStages = [
    ["rx", "first array limit pass empty"],
    ["dispatch", "link ports init configure setup start port queue library"],
    ["ring", "rings hooks tag feed run observe"],
    ["nic", "pair write status replace miss tail"],
    ["batch", "parse decide port index collect flush guard before"],
    ["short", "cases fill tx bytes release free stats drain end compare probe result"],
    ["done", "space record publish read dd cleanup"],
    ["cores", "wait cpus select assign launch running next"]
];
assert.equal(pmdIO.phases.length, pmdStages.length);
for (const [i, [stage, keys]] of pmdStages.entries()) {
    const phase = pmdIO.phases[i];
    const previous = i ? pmdIO.phases[i - 1] : memoryDma.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`30.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `pmd30-${stage}-${key}`));
}
assert.equal(pmdIO.steps.get("pmd30-rx-first").start, memoryDma.steps.get("mem29-queue-next").start);
assert.match(pmdIO.steps.get("pmd30-dispatch-port").start, /rte_eth_fp_ops\[in\]/);
assert.match(pmdIO.steps.get("pmd30-dispatch-library").start, /dladdr.*rx_pkt_burst.*tx_pkt_burst/);
assert.match(pmdIO.steps.get("pmd30-ring-hooks").start, /rte_eth_add_rx_callback.*after_rx/);
assert.match(pmdIO.steps.get("pmd30-ring-feed").end, /rte_ring_enqueue\(rx/);
assert.match(pmdIO.steps.get("pmd30-nic-replace").end, /sw_ring.*rx_pkts/);
assert.match(pmdIO.steps.get("pmd30-batch-collect").end, /tx\[index\].*rx\[i\]/);
assert.match(pmdIO.steps.get("pmd30-short-tx").start, /sent = rte_eth_tx_burst/);
assert.match(pmdIO.steps.get("pmd30-short-release").end, /free_packets\(packets \+ sent.*count - sent/);
assert.match(pmdIO.steps.get("pmd30-short-drain").end, /rte_pktmbuf_free/);
assert.match(pmdIO.steps.get("pmd30-short-compare").start, /ABC.*XYA.*XYZ/);
assert.match(pmdIO.steps.get("pmd30-short-probe").start, /flush_egress.*output->tx_packets/);
assert.equal(pmdIO.steps.get("pmd30-short-result").end, "worker count=3 sent=0");
assert.match(pmdIO.steps.get("pmd30-done-cleanup").start, /驱动回收/);
assert.match(pmdIO.steps.get("pmd30-cores-assign").end, /queue_id = worker_index/);
assert.match(pmdIO.steps.get("pmd30-cores-next").start, /process_ingress\(worker, &runtime->devices.ports\[i\]/);
assert.equal(pmdIO.phases.at(-1).handover, "31.1 两个 worker 怎样分队列");

const multicore = routes.get("multicore");
for (const source of [pmdIO, routes.get("tx-pool-rss"), routes.get("packet-stats"), routes.get("burst-cost"), routes.get("architecture")])
    assert.ok(source.related.includes(multicore.id) && multicore.related.includes(source.id));
const multicoreStages = [
    ["queue", "scan rx tx assign rss config pair second"],
    ["launch", "shared fields cpu test reset start call success arg"],
    ["state", "register online release acquire check wait heartbeat"],
    ["stats", "local delta flush merge declare add read query sample guard"],
    ["publish", "a hold rule prepare build exchange enter load match drop count ad"],
    ["qsbr", "retire link check first resume report progress destroy last"],
    ["stop", "join request loop load unregister finish wait clear test"],
    ["base", "bytes read queue total repeat log next"]
];
assert.equal(multicore.phases.length, multicoreStages.length);
for (const [i, [stage, keys]] of multicoreStages.entries()) {
    const phase = multicore.phases[i];
    const previous = i ? multicore.phases[i - 1] : pmdIO.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`31.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `mc31-${stage}-${key}`));
}
assert.equal(multicore.steps.get("mc31-queue-scan").start, pmdIO.steps.get("pmd30-cores-next").start);
assert.match(multicore.steps.get("mc31-queue-rss").start, /nb_queues > 1U.*rss_hf == 0/);
assert.match(multicore.steps.get("mc31-launch-call").start, /rte_eal_remote_launch.*dppd_worker_main/);
assert.match(multicore.steps.get("mc31-state-release").start, /DPPD_WORKER_RUNNING.*memory_order_release/);
assert.equal(multicore.steps.get("mc31-base-log").end, "run=5 verified");
assert.match(multicore.steps.get("mc31-state-acquire").start, /state.*memory_order_acquire/);
assert.match(multicore.steps.get("mc31-stats-add").start, /atomic_fetch_add_explicit.*memory_order_relaxed/);
assert.match(multicore.steps.get("mc31-stats-read").start, /atomic_load_explicit.*memory_order_relaxed/);
assert.match(multicore.steps.get("mc31-stats-sample").end, /q1.rx_packets == 0.*q1.tx_packets == 0/);
assert.match(multicore.steps.get("mc31-publish-hold").start, /entered.*memory_order_acquire/);
assert.match(multicore.steps.get("mc31-publish-exchange").start, /atomic_exchange_explicit.*active.*memory_order_release/);
assert.match(multicore.steps.get("mc31-publish-load").end, /atomic_load_explicit.*active.*memory_order_acquire/);
assert.match(multicore.steps.get("mc31-qsbr-check").start, /rte_rcu_qsbr_check.*token, false/);
assert.match(multicore.steps.get("mc31-qsbr-first").end, /pending\(software\) && rte_ring_empty/);
assert.match(multicore.steps.get("mc31-qsbr-resume").start, /resume.*memory_order_release/);
assert.match(multicore.steps.get("mc31-qsbr-report").start, /worker_quiescent.*queue_id/);
assert.match(multicore.steps.get("mc31-qsbr-last").start, /wait_heartbeat.*workers\[1\]/);
assert.match(multicore.steps.get("mc31-stop-request").start, /stop_requested, true, memory_order_release/);
assert.match(multicore.steps.get("mc31-stop-wait").start, /rte_eal_wait_lcore/);
assert.match(multicore.steps.get("mc31-base-queue").end, /policy_drops == 1.*tx_drops == 0/);
assert.match(multicore.steps.get("mc31-base-next").start, /dppd_stats_read.*workers\[i\].stats/);
assert.equal(multicore.phases.at(-1).handover, "32.1 从累计计数算出速率");

const throughput = routes.get("throughput");
for (const source of [multicore, routes.get("packet-stats"), routes.get("burst-cost"), pmdIO, routes.get("flow-query"), routes.get("architecture")])
    assert.ok(source.related.includes(throughput.id) && throughput.related.includes(source.id));
const throughputStages = [
    ["rate", "read total field batch delta elapsed"],
    ["setup", "cases build cpu knobs size ports capacity ring start header number bulk"],
    ["timer", "warm initial clock measure window pending done wait"],
    ["deliver", "send drain identity sum balance pool"],
    ["burst", "rx count empty parse flush check"],
    ["drop", "queued first second overlap loss"],
    ["compare", "row collect rotate csv offline unique validate mpps median"],
    ["hardware", "generation software handle query ready support next"]
];
assert.equal(throughput.phases.length, throughputStages.length);
for (const [i, [stage, keys]] of throughputStages.entries()) {
    const phase = throughput.phases[i];
    const previous = i ? throughput.phases[i - 1] : multicore.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`32.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `tp32-${stage}-${key}`));
}
assert.equal(throughput.steps.get("tp32-rate-read").start, multicore.steps.get("mc31-base-next").start);
assert.match(throughput.steps.get("tp32-rate-delta").start, /after.rx_packets - before.rx_packets/);
assert.match(throughput.steps.get("tp32-setup-cases").start, /"base": \(32, 64\).*"small": \(16, 64\).*"tight": \(32, 16\)/);
assert.match(throughput.steps.get("tp32-setup-capacity").start, /RING_F_EXACT_SZ/);
assert.match(throughput.steps.get("tp32-setup-bulk").start, /rte_ring_enqueue_bulk.*WINDOW/);
assert.match(throughput.steps.get("tp32-timer-warm").start, /run_windows.*0, WARMUP/);
assert.match(throughput.steps.get("tp32-timer-measure").start, /run_windows.*WARMUP, WINDOWS/);
assert.match(throughput.steps.get("tp32-timer-done").start, /pending == WINDOW/);
assert.match(throughput.steps.get("tp32-timer-done").end, /completed.*memory_order_release/);
assert.match(throughput.steps.get("tp32-timer-wait").start, /completed.*memory_order_acquire/);
assert.match(throughput.steps.get("tp32-timer-wait").end, /received \+= drain/);
assert.match(throughput.steps.get("tp32-deliver-drain").end, /rte_ring_dequeue_bulk/);
assert.match(throughput.steps.get("tp32-deliver-balance").start, /sent == received.*input == sent \+ lost/);
assert.match(throughput.steps.get("tp32-burst-rx").start, /rte_eth_rx_burst.*burst_size/);
assert.match(throughput.steps.get("tp32-burst-check").end, /batches == input \/ burst/);
assert.match(throughput.steps.get("tp32-drop-second").end, /free_packets\(packets \+ sent/);
assert.match(throughput.steps.get("tp32-drop-overlap").end, /tx_queue_drops \+= count - sent/);
assert.match(throughput.steps.get("tp32-compare-csv").start, /elapsed_ns,rx,tx,queue_drops,received,rx_batches/);
assert.match(throughput.steps.get("tp32-compare-mpps").start, /received \* 1000 \/ ns/);
assert.match(throughput.steps.get("tp32-compare-median").end, /file=sys.stderr/);
assert.match(throughput.steps.get("tp32-hardware-software").start, /dppd_software_backend_contains_version/);
assert.match(throughput.steps.get("tp32-hardware-query").start, /dppd_rte_flow_backend_query_count/);
assert.equal(throughput.steps.get("tp32-hardware-next").start, "return backend->api.query_count(handle, hits, bytes, error);");
assert.equal(throughput.phases.at(-1).handover, "33.1 查到命中就能确认卸载吗");

const nicProof = routes.get("nic-proof");
for (const id of ["throughput", "flow-query", "transfer-review", "hardware-rules", "count-error", "architecture"])
    assert.ok(routes.get(id).related.includes(nicProof.id) && nicProof.related.includes(id));
const proofStages = [
    ["query", "entry bind read valid software output where"],
    ["require", "ports rule probe dispatch miss driver wrap record cache apply plan call validate ordinary failed rejected"],
    ["prefer", "again policy constraint plan rerun run records result confirm calls"],
    ["packets", "config base begin ids rx drop flush wait verify balance baseline filtered"],
    ["gate", "preflight scan classify blocked report observed protect readonly"],
    ["transfer", "peer ports create begin frames pause send receive resume"],
    ["evidence", "fixture pcap count worker cases verify log"],
    ["design", "stage cleanup exit review status count next"]
];
assert.equal(nicProof.phases.length, proofStages.length);
for (const [i, [stage, keys]] of proofStages.entries()) {
    const phase = nicProof.phases[i];
    const previous = i ? nicProof.phases[i - 1] : throughput.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`33.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `np33-${stage}-${key}`));
}
assert.equal(nicProof.steps.get("np33-query-entry").start, throughput.steps.get("tp32-hardware-next").start);
assert.match(nicProof.steps.get("np33-query-valid").start, /!query.hits_set.*!query.bytes_set/);
assert.match(nicProof.steps.get("np33-require-rule").start, /DPPD_FALLBACK_REQUIRE_HARDWARE/);
assert.match(nicProof.steps.get("np33-require-wrap").end, /--wrap=rte_flow_validate/);
assert.match(nicProof.steps.get("np33-require-driver").start, /rte_flow_validate/);
assert.match(nicProof.steps.get("np33-require-rejected").start, /validations == 2.*rc == driver_code/);
assert.match(nicProof.steps.get("np33-prefer-policy").start, /DPPD_FALLBACK_PREFER_HARDWARE/);
assert.match(nicProof.steps.get("np33-prefer-policy").end, /backend_token == 0.*rule_supported/);
assert.match(nicProof.steps.get("np33-prefer-confirm").start, /PREFER_HARDWARE.*DPPD_PLAN_BACKEND_SOFTWARE/);
assert.match(nicProof.steps.get("np33-packets-ids").start, /id % 11 == 0/);
assert.match(nicProof.steps.get("np33-packets-wait").end, /first.generation == generation.*last.generation == generation/);
assert.match(nicProof.steps.get("np33-packets-filtered").start, /11,22,33,44,55,66,77,88,99,110/);
assert.match(nicProof.steps.get("np33-gate-blocked").start, /physical_candidate/);
assert.match(nicProof.steps.get("np33-gate-readonly").end, /live_run/);
assert.match(nicProof.steps.get("np33-transfer-create").start, /transfer-apply/);
assert.match(nicProof.steps.get("np33-transfer-pause").start, /wait_stopped/);
assert.match(nicProof.steps.get("np33-transfer-pause").end, /all_tasks_stopped/);
assert.match(nicProof.steps.get("np33-evidence-pcap").start, /Counter/);
assert.match(nicProof.steps.get("np33-evidence-worker").start, /rx_packets.*rx_bytes.*tx_packets.*tx_bytes/);
assert.match(nicProof.steps.get("np33-evidence-verify").start, /verify_packet_evidence/);
assert.match(nicProof.steps.get("np33-design-exit").end, /"blocked": 2, "partial": 3/);
assert.equal(nicProof.steps.get("np33-design-next").start, "rc = build_request(argc - argument, argv + argument, &request);");

const ruleInspect = routes.get("rule-inspect");
for (const id of ["nic-proof", "count-error", "linux-debug", "flow-query", "architecture"])
    assert.ok(routes.get(id).related.includes(ruleInspect.id) && ruleInspect.related.includes(id));
const inspectStages = [
    ["need", "entry status where count numbers"],
    ["design", "connections restore replan one operation request response size"],
    ["parse", "command header range generation format exchange send dispatch managed check guard"],
    ["version", "case first expected locations plain settings installed exact recheck software hardware"],
    ["output", "zero valid commit send header error identity numbers"],
    ["test", "arguments limits invalid fixture software hit guard fake driver empty none"],
    ["linux", "start client fixture initial replace compare parallel last before stale disabled old end"],
    ["review", "cli control worker metrics driver evidence next"]
];
assert.equal(ruleInspect.phases.length, inspectStages.length);
for (const [i, [stage, keys]] of inspectStages.entries()) {
    const phase = ruleInspect.phases[i];
    const previous = i ? ruleInspect.phases[i - 1] : nicProof.phases.at(-1);
    assert.equal(previous.handover, phase.title);
    assert.ok(phase.title.startsWith(`34.${i + 1} `));
    assert.deepEqual(phase.steps, keys.split(" ").map(key => `ri34-${stage}-${key}`));
}
assert.equal(ruleInspect.steps.get("ri34-need-entry").start, nicProof.steps.get("np33-design-next").start);
assert.match(ruleInspect.steps.get("ri34-design-operation").end, /DPPD_MANAGEMENT_RULE_INSPECT/);
assert.match(ruleInspect.steps.get("ri34-design-request").end, /rule_status/);
assert.match(ruleInspect.steps.get("ri34-parse-command").start, /argc == 2.*argc == 3.*"rule-inspect"/);
assert.match(ruleInspect.steps.get("ri34-parse-generation").start, /"any"/);
assert.equal(ruleInspect.steps.get("ri34-version-first").file, "lib/management/server.c");
assert.match(ruleInspect.steps.get("ri34-version-expected").end, /-ESTALE/);
assert.match(ruleInspect.steps.get("ri34-version-recheck").end, /-ESTALE/);
assert.match(ruleInspect.steps.get("ri34-output-valid").start, /!query.hits_set.*!query.bytes_set/);
assert.match(ruleInspect.steps.get("ri34-output-numbers").start, /installed->has_count/);
assert.equal(ruleInspect.steps.get("ri34-test-fixture").file, "tests/unit/test_rule_status.c");
assert.match(ruleInspect.steps.get("ri34-test-hit").end, /hits == 1.*bytes == 64.*count_queries == 0/);
assert.match(ruleInspect.steps.get("ri34-test-empty").end, /memcmp.*rule_inspect.*empty/);
assert.match(ruleInspect.steps.get("ri34-linux-replace").start, /rule-inspect 20 1.*ESTALE/);
assert.match(ruleInspect.steps.get("ri34-linux-parallel").end, /expected_line\(old\).*expected_line\(old \+ 1\)/);
assert.match(ruleInspect.steps.get("ri34-linux-end").end, /"final_generation": 14/);
assert.equal(ruleInspect.steps.get("ri34-review-next").start, nicProof.steps.get("np33-gate-blocked").start);
assert.equal(ruleInspect.phases.at(-1).handover, "补验物理网卡卸载");

const step = { file: "example.c", start: "a", end: "b" };
assert.deepEqual(locateSource(" a\r\n  b\r\n", step), { start: 0, end: 1, endColumn: 3 });
assert.throws(() => locateSource("a\na\nb", step));
assert.throws(() => locateSource("b", step));
assert.throws(() => locateSource(["a", ...Array(24).fill(""), "b"].join("\n"), step));
console.log(`Verified ${checked} source anchors in ${routes.size} routes`);
