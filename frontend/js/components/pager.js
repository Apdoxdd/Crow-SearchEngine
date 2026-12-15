// pager.js - renders  < Prev  [1] 2 3 4  Next >
//
//   CrowPager.render(containerElement, {
//       page: 1,                 // current page, starting at 1
//       pageCount: 4,
//       onChange: (page) => {}   // called when a page is chosen
//   });
//
// With one page or fewer the container is hidden.

(function () {
    "use strict";

    function render(container, options) {

        const { page, pageCount, onChange } = options;

        container.replaceChildren();

        if (pageCount <= 1) {
            container.hidden = true;
            return;
        }

        container.hidden = false;

        function makeButton(label, target, disabled) {

            const button = document.createElement("button");
            button.type = "button";
            button.className = "pager__link";
            button.textContent = label;
            button.disabled = disabled;

            if (!disabled) {
                button.addEventListener("click", () => onChange(target));
            }

            return button;
        }

        container.appendChild(makeButton("< Prev", page - 1, page <= 1));

        for (let i = 1; i <= pageCount; i++) {

            if (i === page) {
                const current = document.createElement("span");
                current.className = "pager__current";
                current.setAttribute("aria-current", "page");
                current.textContent = `[${i}]`;
                container.appendChild(current);
            } else {
                container.appendChild(makeButton(String(i), i, false));
            }
        }

        container.appendChild(makeButton("Next >", page + 1, page >= pageCount));
    }

    window.CrowPager = { render };

})();
