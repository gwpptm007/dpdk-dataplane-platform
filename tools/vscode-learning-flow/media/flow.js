(() => {
    const vscode = acquireVsCodeApi();
    const picker = document.querySelector("[data-route-picker]");
    const saved = vscode.getState();
    const byRoute = { acl: saved?.step, ...saved?.byRoute };
    const routes = new Map();
    let active;
    let request = 0;

    function select(route, index, scroll) {
        if (route !== active || index < 0 || index >= route.steps.length)
            return;
        const button = route.steps[index];
        route.selected = index;
        route.steps.forEach((step, i) => {
            if (i === index) step.setAttribute("aria-current", "step");
            else step.removeAttribute("aria-current");
        });
        route.prev.disabled = index === 0;
        route.next.disabled = index === route.steps.length - 1;
        route.position.textContent = `${index + 1} / ${route.steps.length}`;
        route.current.textContent = button.querySelector(".step-heading").textContent;
        route.detail.textContent = button.dataset.detail;
        route.location.textContent = "正在定位源码…";
        route.location.classList.remove("error");
        if (scroll)
            button.scrollIntoView({ block: "nearest" });
        byRoute[route.id] = button.dataset.step;
        vscode.setState({ route: route.id, byRoute });
        vscode.postMessage({ kind: "jump", route: route.id, id: button.dataset.step, request: ++request });
    }

    for (const element of document.querySelectorAll("section[data-route]")) {
        const route = {
            id: element.dataset.route,
            element,
            steps: [...element.querySelectorAll("[data-step]")],
            prev: element.querySelector("[data-prev]"),
            next: element.querySelector("[data-next]"),
            position: element.querySelector("[data-position]"),
            location: element.querySelector("[data-location]"),
            current: element.querySelector("[data-current]"),
            detail: element.querySelector("[data-step-detail]"),
            selected: 0
        };
        routes.set(route.id, route);
        route.steps.forEach((button, index) => button.addEventListener("click", () => select(route, index, false)));
        route.prev.addEventListener("click", () => select(route, route.selected - 1, true));
        route.next.addEventListener("click", () => select(route, route.selected + 1, true));
    }

    function openRoute(id) {
        active = routes.get(id);
        for (const route of routes.values())
            route.element.hidden = route !== active;
        picker.value = id;
        window.scrollTo(0, 0);
        const index = active.steps.findIndex(button => button.dataset.step === byRoute[id]);
        select(active, Math.max(0, index), index > 0);
    }

    picker.addEventListener("change", () => openRoute(picker.value));
    for (const button of document.querySelectorAll("[data-open-route]"))
        button.addEventListener("click", () => openRoute(button.dataset.openRoute));
    window.addEventListener("message", ({ data }) => {
        if (!data || data.request !== request || !active)
            return;
        if (data.kind === "located") {
            const lines = data.start === data.end ? data.start : `${data.start}–${data.end}`;
            active.location.textContent = `${data.file}:${lines}`;
        } else if (data.kind === "failed") {
            active.location.textContent = data.text;
            active.location.classList.add("error");
        }
    });
    openRoute(routes.has(saved?.route) ? saved.route : picker.value);
})();
