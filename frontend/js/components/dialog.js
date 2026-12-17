// dialog.js - a Mac-style alert box.
//
//   CrowDialog.alert({
//       title:   "AI Overview",          // text in the title bar
//       heading: "Coming soon!",         // big line
//       message: "It is not ready yet.", // smaller line (optional)
//       button:  "OK"                    // button label (optional)
//   })
//   -> Promise that resolves when the box is closed
//
// Closes with the button, Enter, Escape, the close box in the title bar,
// or a click outside the box. Focus goes back to whatever had it before.
// (The browser's own alert() is not used: it may not work inside the app.)

(function () {
    "use strict";

    let closeCurrent = null;


    function el(tag, className, text) {

        const node = document.createElement(tag);

        if (className) { node.className = className; }
        if (text) { node.textContent = text; }

        return node;
    }


    function alertBox(options) {

        // Only one box at a time.
        if (closeCurrent) {
            closeCurrent();
        }

        const opener = document.activeElement;

        return new Promise((resolve) => {

            const backdrop = el("div", "dialog-backdrop");

            const box = el("section", "window dialog");
            box.setAttribute("role", "alertdialog");
            box.setAttribute("aria-modal", "true");
            box.setAttribute("aria-labelledby", "crow-dialog-heading");
            box.setAttribute("aria-describedby", "crow-dialog-message");

            // ---------- Title bar ----------
            const titlebar = el("header", "window__titlebar");

            const closeBox = el("button", "window__box");
            closeBox.type = "button";
            closeBox.tabIndex = -1;
            closeBox.setAttribute("aria-label", "Close");

            const title = el("h2", "window__title", options.title || "");

            titlebar.append(closeBox, title, el("span", "window__box window__box--zoom"));

            // ---------- Body ----------
            const body = el("div", "window__body");

            const content = el("div", "dialog__content");

            const text = el("div", "dialog__text");

            const heading = el("p", "dialog__heading", options.heading || "");
            heading.id = "crow-dialog-heading";

            text.appendChild(heading);

            if (options.message) {
                const message = el("p", "dialog__message", options.message);
                message.id = "crow-dialog-message";
                text.appendChild(message);
            }

            content.append(window.CrowIcon.create("mac-face", "dialog"), text);

            const buttons = el("div", "dialog__buttons");

            const ok = el("button", "btn btn--default", options.button || "OK");
            ok.type = "button";

            buttons.appendChild(ok);
            body.append(content, buttons);

            box.append(titlebar, body);
            backdrop.appendChild(box);
            document.body.appendChild(backdrop);


            // ---------- Closing ----------
            function onKey(event) {

                if (event.key === "Escape") {
                    event.preventDefault();
                    close();
                }

                // Only one thing can be focused while the box is open.
                if (event.key === "Tab") {
                    event.preventDefault();
                    ok.focus();
                }
            }

            function close() {

                document.removeEventListener("keydown", onKey, true);
                backdrop.remove();
                closeCurrent = null;

                if (opener && typeof opener.focus === "function") {
                    opener.focus();
                }

                resolve();
            }

            closeCurrent = close;

            ok.addEventListener("click", close);
            closeBox.addEventListener("click", close);

            backdrop.addEventListener("mousedown", (event) => {
                if (event.target === backdrop) {
                    close();
                }
            });

            document.addEventListener("keydown", onKey, true);

            ok.focus();
        });
    }


    window.CrowDialog = { alert: alertBox };

})();
