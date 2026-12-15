// icon.js - creates icon slots for named icons.
//
// From JavaScript:
//   CrowIcon.create("trash", "lg")  ->  <span class="icon-slot icon-slot--lg"><img></span>
//
// From HTML (replaced on page load):
//   <span data-icon="trash" data-size="lg"></span>
//
// Icons are loaded from ../assets/icons/<name>.svg
// If the file does not exist, the image is removed and the bordered
// placeholder box is left in its place.

(function () {
    "use strict";

    const ICON_DIR = "../assets/icons/";

    function create(name, size) {

        const slot = document.createElement("span");
        slot.className = "icon-slot" + (size ? ` icon-slot--${size}` : "");

        const img = document.createElement("img");
        img.alt = "";
        img.draggable = false;

        // Attach listeners before setting src so cached files are not missed.
        img.addEventListener("load", () => slot.classList.add("is-loaded"));
        img.addEventListener("error", () => img.remove());

        img.src = `${ICON_DIR}${name}.svg`;

        slot.appendChild(img);

        return slot;
    }

    // Replace every <span data-icon="..."> with a real icon slot.
    function mountMarked() {

        document.querySelectorAll("[data-icon]").forEach((host) => {

            const slot = create(host.dataset.icon, host.dataset.size);

            // Keep any classes the author put on the placeholder.
            slot.classList.add(...host.classList);

            host.replaceWith(slot);
        });
    }

    window.CrowIcon = { create };

    if (document.readyState === "loading") {
        document.addEventListener("DOMContentLoaded", mountMarked);
    } else {
        mountMarked();
    }

})();
