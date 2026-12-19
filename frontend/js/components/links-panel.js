// links-panel.js - the "Trending & Popular Results" window.
//
// It shows the links from frontend/data/links.json, top to bottom in the
// same order as in the file. Page markup (home.html):
//
//   <section id="trending-panel" class="window">
//       <header class="window__titlebar"> ... </header>
//       <div class="window__body mac-scroll"></div>
//   </section>
//
// Each link gets an icon: github.com -> "github", linkedin.com -> "linkedin",
// anything else -> "globe" (files in assets/icons/).
//
// Clicking a link opens it in the system browser (desktop app) or in a
// new tab (plain browser). The file is read again whenever the window
// gets focus, so edits to links.json show up without a restart.
//
// For testing in a browser: CrowLinks.reload() asks for the links again.

(function () {
    "use strict";

    const DEFAULT_PATH = "frontend/data/links.json";


    function el(tag, className, text) {

        const node = document.createElement(tag);

        if (className) { node.className = className; }
        if (text) { node.textContent = text; }

        return node;
    }


    // Which icon belongs to a link.
    function iconFor(url) {

        let host = "";

        try {
            host = new URL(url).hostname.toLowerCase();
        } catch (error) {
            return "globe";
        }

        if (host === "github.com" || host.endsWith(".github.com")) {
            return "github";
        }

        if (host === "linkedin.com" || host.endsWith(".linkedin.com") || host === "lnkd.in") {
            return "linkedin";
        }

        return "globe";
    }


    // "https://www.example.com/a/b" -> "example.com/a/b"
    function shortAddress(url) {

        try {
            const parsed = new URL(url);
            const path = parsed.pathname === "/" ? "" : parsed.pathname;

            return parsed.hostname.replace(/^www\./, "") + path;
        } catch (error) {
            return url;
        }
    }


    function isUsable(link) {

        return Boolean(link)
            && typeof link.url === "string"
            && /^https?:\/\//i.test(link.url);
    }


    function mount(panel) {

        const body = panel.querySelector(".window__body");

        if (!body) {
            return;
        }

        const root = el("div", "links");
        body.replaceChildren(root);

        let lastKey = "";


        function note(text, isError) {

            return el("p", isError ? "links__note links__note--error" : "links__note", text);
        }


        function makeItem(link) {

            const item = el("li", "links__item");

            const label = (typeof link.title === "string" && link.title)
                ? link.title
                : shortAddress(link.url);

            const description = (typeof link.description === "string" && link.description)
                ? link.description
                : shortAddress(link.url);

            const anchor = el("a", "links__title", label);
            anchor.href = link.url;
            anchor.target = "_blank";
            anchor.rel = "noopener noreferrer";
            anchor.title = `${label}\n${link.url}`;

            const text = el("div", "links__text");
            text.append(anchor, el("p", "links__desc", description));

            item.append(window.CrowIcon.create(iconFor(link.url), "link"), text);

            return item;
        }


        function render(response) {

            root.replaceChildren();

            // No native backend: the page is open in a plain browser.
            if (!response) {
                root.appendChild(note(
                    `Your links show up here in the desktop app. Add them to ${DEFAULT_PATH}.`
                ));
                return;
            }

            if (!response.success) {
                root.appendChild(note(response.error || "Could not read the links.", true));

                if (response.path) {
                    root.appendChild(note(response.path));
                }

                return;
            }

            const links = (response.links || []).filter(isUsable);

            if (links.length === 0) {
                root.appendChild(note(
                    `No links yet. Add some to ${response.path || DEFAULT_PATH}.`
                ));
                return;
            }

            const list = el("ul", "links__list");

            links.forEach((link) => list.appendChild(makeItem(link)));

            root.appendChild(list);

            if (response.skipped > 0) {
                root.appendChild(note(
                    `${response.skipped} ${response.skipped === 1 ? "entry was" : "entries were"} skipped: each one needs a url that starts with http:// or https://.`
                ));
            }
        }


        async function load() {

            let response;

            try {
                response = await window.CrowAPI.linksList();
            } catch (error) {
                response = { success: false, error: error.message };
            }

            // Only redraw when something changed.
            const key = JSON.stringify(response);

            if (key === lastKey) {
                return;
            }

            lastKey = key;

            render(response);
        }


        // Open links in the system browser when running as the desktop app.
        root.addEventListener("click", (event) => {

            const anchor = event.target.closest("a[href]");

            if (!anchor) {
                return;
            }

            if (typeof window.crowOpenUrl === "function") {
                event.preventDefault();
                window.CrowAPI.openUrl(anchor.href).catch(() => {});
            }
        });


        load();

        // Pick up edits to links.json when the window is used again.
        window.addEventListener("focus", load);

        window.CrowLinks = { reload: load };
    }


    function mountAll() {

        const panel = document.getElementById("trending-panel");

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
