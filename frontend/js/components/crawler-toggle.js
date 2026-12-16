// crawler-toggle.js - the "Discovery" window: a button that turns the
// crawler on and off, with a status line and a data/disk warning.
//
// Page markup (home.html):
//
//   <section id="crawler-panel" class="window">
//       <header class="window__titlebar"> ... </header>
//       <div class="window__body"></div>
//   </section>
//
// It also keeps the Disk Status window up to date when these exist:
//   #disk-status  -> database size    #doc-count -> number of documents

(function () {
    "use strict";

    const NOTE =
        "While on, Ctrl F downloads web pages using your internet data and disk space.";

    // What to show for each crawler state.
    const VIEWS = {
        stopped: {
            text: "Discovery is off.",
            label: "Discover the Internet",
            dots: false, on: false, bar: false, disabled: false
        },
        running: {
            text: "Discovering the internet",
            label: "Stop Discovering the Internet",
            dots: true, on: true, bar: true, disabled: false
        },
        stopping: {
            text: "Finishing downloads",
            label: "Stopping…",
            dots: true, on: true, bar: true, disabled: true
        }
    };

    // Shown when there is no native backend (opened in a normal browser).
    const PREVIEW_VIEW = {
        text: "Not available in the browser preview.",
        label: "Discover the Internet",
        dots: false, on: false, bar: false, disabled: true
    };


    function el(tag, className, text) {

        const node = document.createElement(tag);

        if (className) { node.className = className; }
        if (text) { node.textContent = text; }

        return node;
    }


    function formatBytes(bytes) {

        const units = ["B", "KB", "MB", "GB", "TB"];

        let value = Number(bytes) || 0;
        let unit = 0;

        while (value >= 1024 && unit < units.length - 1) {
            value /= 1024;
            unit++;
        }

        return `${unit === 0 ? value : value.toFixed(1)} ${units[unit]}`;
    }


    // Disk Status window: real database size and document count.
    function showDiskStatus(status) {

        if (!status.available) {
            return;
        }

        const size = document.getElementById("disk-status");
        const docs = document.getElementById("doc-count");

        if (size) {
            size.textContent = formatBytes(status.dbBytes);
        }

        if (docs) {
            const noun = status.documents === 1 ? "document" : "documents";
            docs.textContent = `${status.documents.toLocaleString("en-US")} ${noun}`;
        }
    }


    function mount(panel) {

        const body = panel.querySelector(".window__body");

        if (!body) {
            return;
        }

        // ---------- Build the panel ----------
        const root = el("div", "crawler is-off");

        const statusLine = el("p", "crawler__status");
        statusLine.setAttribute("aria-live", "polite");

        const led = el("span", "crawler__led");
        led.setAttribute("aria-hidden", "true");

        const text = el("span", "crawler__text", "Checking…");

        const dots = el("span", "crawler__dots");
        dots.setAttribute("aria-hidden", "true");
        dots.hidden = true;
        dots.append(el("span", "", "."), el("span", "", "."), el("span", "", "."));

        statusLine.append(led, text, dots);

        const button = el("button", "btn btn--wide btn--default", VIEWS.stopped.label);
        button.type = "button";
        button.disabled = true;

        const bar = el("div", "crawler__bar");
        bar.hidden = true;

        const error = el("p", "crawler__error");
        error.setAttribute("role", "alert");
        error.hidden = true;

        const note = el("p", "crawler__note", NOTE);

        root.append(statusLine, button, bar, error, note);
        body.replaceChildren(root);


        // ---------- Show a status ----------
        function render(status) {

            const view = status.available ? VIEWS[status.state] : PREVIEW_VIEW;

            const mode = !status.available
                ? "unavailable"
                : status.state === "stopped" ? "off" : status.state;

            root.className = `crawler is-${mode}`;

            text.textContent = view.text;
            dots.hidden = !view.dots;

            button.textContent = view.label;
            button.disabled = view.disabled;
            button.className = view.on
                ? "btn btn--wide btn--on"
                : "btn btn--wide btn--default";

            bar.hidden = !view.bar;

            error.textContent = status.error;
            error.hidden = !status.error;

            showDiskStatus(status);
        }


        // ---------- Click: turn discovery on or off ----------
        button.addEventListener("click", async () => {

            const current = window.CrowCrawler.get();

            if (!current || !current.available || current.state === "stopping") {
                return;
            }

            const turnOn = current.state !== "running";

            // The next status re-enables the button.
            button.disabled = true;

            await window.CrowCrawler.set(turnOn);
        });


        window.CrowCrawler.subscribe(render);
    }


    function mountAll() {

        const panel = document.getElementById("crawler-panel");

        if (panel) {
            mount(panel);
        }
    }

    if (document.readyState === "loading") {
        document.addEventListener("DOMContentLoaded", mountAll);
    } else {
        mountAll();
    }

})();
