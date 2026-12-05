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

const step = { file: "example.c", start: "a", end: "b" };
assert.deepEqual(locateSource(" a\r\n  b\r\n", step), { start: 0, end: 1, endColumn: 3 });
assert.throws(() => locateSource("a\na\nb", step));
assert.throws(() => locateSource("b", step));
assert.throws(() => locateSource(["a", ...Array(24).fill(""), "b"].join("\n"), step));
console.log(`Verified ${checked} source anchors in ${routes.size} routes`);
