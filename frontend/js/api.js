// api.js - the only file that talks to the C++ bindings.
//
//   CrowAPI.search(query)        -> { success, results, total, limit, elapsed_ms, ... }
//   CrowAPI.openUrl(url)         -> true / false
//   CrowAPI.crawlerStatus()      -> { success, state, documents, db_bytes } or null
//                                   (null = no native backend, e.g. browser preview)
//   CrowAPI.setCrawler(enabled)  -> { success, state, documents, db_bytes, error? }

(function () {
    "use strict";

    // The C++ side returns JSON, which the webview usually hands over
    // already parsed. Accept both.
    function parseResponse(response) {

        return typeof response === "string"
            ? JSON.parse(response)
            : response;
    }


    window.CrowAPI = {

        async search(query) {

            // Check whether the native C++ binding exists.
            if (typeof window.crowSearch !== "function") {
                throw new Error(
                    "The C++ search binding is not connected yet."
                );
            }

            // Call the native C++ function.
            return parseResponse(await window.crowSearch(query));
        },


        // Open a link in the system browser (desktop app only).
        // Resolves to true when the app handled it, false otherwise.
        async openUrl(url) {

            if (typeof window.crowOpenUrl !== "function") {
                return false;
            }

            const parsed = parseResponse(await window.crowOpenUrl(url));

            return Boolean(parsed && parsed.success);
        },


        // Current crawler state. Resolves to null when there is no backend.
        async crawlerStatus() {

            if (typeof window.crowCrawlerStatus !== "function") {
                return null;
            }

            return parseResponse(await window.crowCrawlerStatus());
        },


        // Turn the crawler on (true) or off (false).
        async setCrawler(enabled) {

            if (typeof window.crowCrawlerSet !== "function") {
                throw new Error("The crawler control is not connected yet.");
            }

            return parseResponse(await window.crowCrawlerSet(Boolean(enabled)));
        }

    };

})();
