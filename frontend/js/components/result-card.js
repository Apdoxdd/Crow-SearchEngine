// result-card.js - builds one search result card.
//
//   const card = CrowResultCard.create({ title, url, score, snippet? });
//
// The third line shows result.snippet when the backend provides one,
// otherwise the relevance score.
//
// Result data comes from crawled pages, so it is only ever set as
// text, and links are only made for http(s) URLs.
//
// Inside the desktop app a click opens the link in the system browser
// (window.crowOpenUrl); in a normal browser it opens a new tab.

(function () {
    "use strict";

    function isSafeUrl(url) {
        return /^https?:\/\//i.test(url);
    }

    function describe(result) {

        if (result.snippet) {
            return String(result.snippet);
        }

        const score = Number(result.score);

        return Number.isFinite(score)
            ? `Relevance score: ${score.toFixed(3)}`
            : "";
    }

    function create(result) {

        const card = document.createElement("article");
        card.className = "result-card box";

        const url = String(result.url || "");
        const label = result.title || url || "(untitled)";

        // Title (a link only when the URL is safe)
        const heading = document.createElement("h3");
        heading.className = "result-card__title";

        if (isSafeUrl(url)) {
            const link = document.createElement("a");
            link.href = url;
            link.target = "_blank";
            link.rel = "noopener noreferrer";
            link.textContent = label;

            link.addEventListener("click", (event) => {

                // In the desktop app, hand the link to the system browser.
                if (typeof window.crowOpenUrl === "function") {
                    event.preventDefault();
                    window.CrowAPI.openUrl(url).catch(() => {});
                }
            });

            heading.appendChild(link);
        } else {
            heading.textContent = label;
        }

        card.appendChild(heading);

        // URL line
        const urlLine = document.createElement("p");
        urlLine.className = "result-card__url";
        urlLine.textContent = url;
        card.appendChild(urlLine);

        // Description line
        const text = describe(result);

        if (text) {
            const desc = document.createElement("p");
            desc.className = "result-card__desc";
            desc.textContent = text;
            card.appendChild(desc);
        }

        return card;
    }

    window.CrowResultCard = { create };

})();
