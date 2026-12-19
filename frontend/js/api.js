// api.js - the only file that talks to the C++ bindings.
//
//   CrowAPI.search(query)        -> { success, results, total, limit, elapsed_ms, ... }
//   CrowAPI.openUrl(url)         -> true / false
//   CrowAPI.crawlerStatus()      -> { success, state, documents, db_bytes } or null
//                                   (null = no native backend, e.g. browser preview)
//   CrowAPI.setCrawler(enabled)  -> { success, state, documents, db_bytes, error? }
//   CrowAPI.historyList()        -> { success, entries: [{ query, time }] } or null
//   CrowAPI.historyAdd(query)    -> { success } or null
//   CrowAPI.historyRemove(query) -> { success } or null
//   CrowAPI.historyClear()       -> { success } or null
//   CrowAPI.linksList()          -> { success, links: [{ title, url, description }],
//                                     skipped, path, error? } or null

(function () {
    "use strict";

    // The C++ side returns JSON, which the webview usually hands over
    // already parsed. Accept both.
    function parseResponse(response) {

        return typeof response === "string"
            ? JSON.parse(response)
            : response;
    }


    // Calls a native function if it exists. Resolves to null when it does not.
    async function callNative(name, ...args) {

        if (typeof window[name] !== "function") {
            return null;
        }

        return parseResponse(await window[name](...args));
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

            const parsed = await callNative("crowOpenUrl", url);

            return Boolean(parsed && parsed.success);
        },


        // Current crawler state. Resolves to null when there is no backend.
        async crawlerStatus() {

            return callNative("crowCrawlerStatus");
        },


        // Turn the crawler on (true) or off (false).
        async setCrawler(enabled) {

            if (typeof window.crowCrawlerSet !== "function") {
                throw new Error("The crawler control is not connected yet.");
            }

            return parseResponse(await window.crowCrawlerSet(Boolean(enabled)));
        },


        // Search history. All four resolve to null when there is no backend.
        async historyList() {

            return callNative("crowHistoryList");
        },

        async historyAdd(query) {

            return callNative("crowHistoryAdd", String(query));
        },

        async historyRemove(query) {

            return callNative("crowHistoryRemove", String(query));
        },

        async historyClear() {

            return callNative("crowHistoryClear");
        },


        // The links for the "Trending & Popular Results" window
        // (frontend/data/links.json). Resolves to null when nothing can
        // supply them (a plain browser that is not served over http).
        async linksList() {

            const native = await callNative("crowLinksList");

            if (native !== null) {
                return native;
            }

            // Browser preview: only works when the page is served over http.
            try {
                const response = await fetch("../data/links.json", { cache: "no-store" });

                if (!response.ok) {
                    return null;
                }

                const data = await response.json();
                const list = Array.isArray(data) ? data : data.links;

                return {
                    success: true,
                    links: Array.isArray(list) ? list : [],
                    skipped: 0,
                    path: "frontend/data/links.json"
                };
            } catch (error) {
                return null;
            }
        }

    };

})();
