// menubar.js - builds the menu bar, desktop icons and status bar.
//
// Markup each page provides (all optional):
//
//   <div id="menubar" class="menubar"
//        data-menus="File,Edit,Search,View,Special"></div>
//
//   <div id="desk-icons" class="desk-icons"
//        data-icons="macstuff,folder,scrap,trash"></div>
//
//   <footer id="statusbar" class="statusbar"
//           data-text="Footer text here"></footer>

(function () {
    "use strict";

    const DEFAULT_MENUS = ["File", "Edit", "Search", "View", "Special"];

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


    // ---------- Menu bar ----------

    function formatTime(date) {
        // Fixed locale so the clock always reads like "10:48 AM".
        return date.toLocaleTimeString("en-US", {
            hour: "numeric",
            minute: "2-digit",
            hour12: true
        });
    }

    function mountMenubar(root) {

        const menus = splitList(root.dataset.menus, DEFAULT_MENUS);

        const apple = document.createElement("button");
        apple.type = "button";
        apple.className = "menubar__apple";
        apple.setAttribute("aria-label", "Apple menu");
        apple.appendChild(window.CrowIcon.create("apple", "sm"));
        root.appendChild(apple);

        menus.forEach((name) => {
            const item = document.createElement("button");
            item.type = "button";
            item.className = "menubar__item";
            item.textContent = name;
            root.appendChild(item);
        });

        const clock = document.createElement("time");
        clock.className = "menubar__clock";
        root.appendChild(clock);

        const tick = () => { clock.textContent = formatTime(new Date()); };
        tick();
        setInterval(tick, 10000);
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

        const icons = document.createElement("span");
        icons.className = "statusbar__icons";

        STATUSBAR_ICONS.forEach((name) => {
            icons.appendChild(window.CrowIcon.create(name, "sm"));
        });

        root.append(text, icons);
    }


    // ---------- Mount ----------

    function mount() {

        const menubar = document.getElementById("menubar");
        const deskIcons = document.getElementById("desk-icons");
        const statusbar = document.getElementById("statusbar");

        if (menubar)   { mountMenubar(menubar); }
        if (deskIcons) { mountDesktopIcons(deskIcons); }
        if (statusbar) { mountStatusbar(statusbar); }
    }

    if (document.readyState === "loading") {
        document.addEventListener("DOMContentLoaded", mount);
    } else {
        mount();
    }

})();
