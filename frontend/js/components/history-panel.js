// history-panel.js - the "History" window on the home page.
//
// Page markup (home.html):
//
//   <section id="history-panel" class="window">
//       <header class="window__titlebar"> ... </header>
//       <div class="window__body"></div>
//   </section>
//
// Each row is a link with data-query, so home.js searches it again
// when it is clicked.

(function () {
    "use strict";

    const CONFIRM_MS = 3000;


    function el(tag, className, text) {

        const node = document.createElement(tag);

        if (className) { node.className = className; }
        if (text) { node.textContent = text; }

        return node;
    }


    // "Dec 17, 10:56 AM"
    function formatTime(seconds) {

        if (!seconds) {
            return "";
        }

        return new Date(seconds * 1000).toLocaleString("en-US", {
            month: "short",
            day: "numeric",
            hour: "numeric",
            minute: "2-digit"
        });
    }


    function mount(panel) {

        const body = panel.querySelector(".window__body");

        if (!body) {
            return;
        }

        // ---------- Build the panel ----------
        const root = el("div", "history");

        const list = el("ul", "history__list mac-scroll");

        const footer = el("div", "history__footer");

        const count = el("span", "history__count");

        const clearButton = el("button", "btn", "Clear History");
        clearButton.type = "button";
        clearButton.disabled = true;

        footer.append(count, clearButton);
        root.append(list, footer);
        body.replaceChildren(root);


        // ---------- Clear: needs a second click to confirm ----------
        let armed = false;
        let timer = null;

        function disarm() {

            armed = false;
            clearTimeout(timer);

            clearButton.textContent = "Clear History";
            clearButton.classList.remove("btn--on");
        }

        clearButton.addEventListener("click", () => {

            if (!armed) {

                armed = true;

                clearButton.textContent = "Click again to clear";
                clearButton.classList.add("btn--on");

                timer = setTimeout(disarm, CONFIRM_MS);

                return;
            }

            disarm();

            window.CrowHistory.clear();
        });


        // ---------- One row ----------
        function makeRow(entry) {

            const row = el("li", "history__item");

            const link = el("a", "history__query", entry.query);
            link.href = "#";
            link.dataset.query = entry.query;

            const when = formatTime(entry.time);

            if (when) {
                link.title = `Searched ${when}`;
            }

            const remove = el("button", "history__remove", "×");
            remove.type = "button";
            remove.title = "Remove from history";
            remove.setAttribute("aria-label", `Remove "${entry.query}" from history`);

            remove.addEventListener("click", () => {
                window.CrowHistory.remove(entry.query);
            });

            row.append(window.CrowIcon.create("search", "sm"), link, remove);

            return row;
        }


        // ---------- Show a list ----------
        function render(entries) {

            list.replaceChildren();

            if (entries.length === 0) {

                list.appendChild(el(
                    "li",
                    "history__empty",
                    "No searches yet. What you search for will show up here."
                ));

            } else {

                entries.forEach((entry) => list.appendChild(makeRow(entry)));
            }

            count.textContent =
                `${entries.length} ${entries.length === 1 ? "search" : "searches"}`;

            clearButton.disabled = entries.length === 0;

            disarm();
        }


        window.CrowHistory.subscribe(render);
    }


    function mountAll() {

        const panel = document.getElementById("history-panel");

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
