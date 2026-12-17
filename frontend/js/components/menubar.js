// menubar.js - builds the desktop icons and the status bar.
// (The menu bar itself was removed. The file keeps its name so the
// pages' <script> tags do not change.)
//
// Markup each page provides (all optional):
//
//   <div id="desk-icons" class="desk-icons"
//        data-icons="macstuff,folder,scrap,trash"></div>
//
//   <footer id="statusbar" class="statusbar"
//           data-text="Footer text here"></footer>
//
// The status bar gets the text on the left, and the clock plus three
// small icons on the right.

(function () {
    "use strict";

    // key used in data-icons  ->  icon file name + visible label
    const DESKTOP_ICONS = {
        macstuff: { icon: "macstuff", label: "MacStuff" },
        folder:   { icon: "folder",   label: "Empty Folder" },
        scrap:    { icon: "scrap",    label: "The Scrap" },
        trash:    { icon: "trash",    label: "Trash" }
    };

    // Small icons at the right end of the status bar.
    const STATUSBAR_ICONS = ["drive", "floppy", "trash"];


    function splitList(value, fallback) {
        if (!value) {
            return fallback;
        }
        return value.split(",").map((s) => s.trim()).filter(Boolean);
    }


    // ---------- Clock ----------

    function formatTime(date) {
        // Fixed locale so the clock always reads like "10:48 AM".
        return date.toLocaleTimeString("en-US", {
            hour: "numeric",
            minute: "2-digit",
            hour12: true
        });
    }


    // ---------- Desktop icons ----------

    function mountDesktopIcons(root) {

        const keys = splitList(root.dataset.icons, []);

        keys.forEach((key) => {

            const def = DESKTOP_ICONS[key];

            if (!def) {
                return;   // unknown key in data-icons: ignore it
            }

            const button = document.createElement("button");
            button.type = "button";
            button.className = "desk-icon";

            const label = document.createElement("span");
            label.className = "desk-icon__label";
            label.textContent = def.label;

            button.append(window.CrowIcon.create(def.icon, "lg"), label);
            root.appendChild(button);
        });

        // Click selects one icon; clicking anywhere else deselects.
        root.addEventListener("click", (event) => {

            const target = event.target.closest(".desk-icon");

            root.querySelectorAll(".desk-icon.is-selected")
                .forEach((el) => el.classList.remove("is-selected"));

            if (target) {
                target.classList.add("is-selected");
                event.stopPropagation();
            }
        });

        document.addEventListener("click", () => {
            root.querySelectorAll(".desk-icon.is-selected")
                .forEach((el) => el.classList.remove("is-selected"));
        });
    }


    // ---------- Status bar ----------

    function mountStatusbar(root) {

        const text = document.createElement("span");
        text.className = "statusbar__text";
        text.textContent = root.dataset.text || "";

        // Right side: the clock, then the small icons.
        const right = document.createElement("span");
        right.className = "statusbar__right";

        const clock = document.createElement("time");
        clock.className = "statusbar__clock";

        const tick = () => { clock.textContent = formatTime(new Date()); };
        tick();
        setInterval(tick, 10000);

        const icons = document.createElement("span");
        icons.className = "statusbar__icons";

        STATUSBAR_ICONS.forEach((name) => {
            icons.appendChild(window.CrowIcon.create(name, "sm"));
        });

        right.append(clock, icons);
        root.append(text, right);
    }


    // ---------- Mount ----------

    function mount() {

        const deskIcons = document.getElementById("desk-icons");
        const statusbar = document.getElementById("statusbar");

        if (deskIcons) { mountDesktopIcons(deskIcons); }
        if (statusbar) { mountStatusbar(statusbar); }
    }

    if (document.readyState === "loading") {
        document.addEventListener("DOMContentLoaded", mount);
    } else {
        mount();
    }

})();
