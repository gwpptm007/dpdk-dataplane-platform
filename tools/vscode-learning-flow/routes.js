"use strict";

const routeIndex = require("./routes/index.json");
const routes = new Map(routeIndex.map(route => {
    const steps = route.id === "acl" ? require("./steps.json") : require(`./routes/${route.id}.json`);
    return [route.id, { ...route, steps: new Map(steps.map(step => [step.id, step])) }];
}));

function locateSource(text, step) {
    const lines = text.split(/\r?\n/);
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
    return { start, end, endColumn: lines[end].length };
}

module.exports = { routes, locateSource };
