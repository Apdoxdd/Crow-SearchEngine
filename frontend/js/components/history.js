// history.js - the list of past searches.
//
//   CrowHistory.list()          -> Promise of [{ query, time }], newest first
//   CrowHistory.add(query)      remember a search (moves it to the top if it exists)
//   CrowHistory.remove(query)   forget one search
//   CrowHistory.clear()         forget everything
//   CrowHistory.subscribe(fn)   fn(entries) now and after every change;
//                               returns a function that unsubscribes
//
// "time" is in seconds since 1970.
//
// In the desktop app the list is kept by the C++ side in a file next
// to the database (survives restarts). In a plain browser (preview)
// it is kept in localStorage instead.

(function () {
    "use strict";

    const STORAGE_KEY = "crow.history";
    const MAX_ENTRIES = 200;

    const listeners = new Set();
    let latest = null;


    // One search, without stray spaces: "  mac   os " -> "mac os".
    function clean(query) {
        return String(query).trim().replace(/\s+/g, " ").slice(0, 500);
    }


    function normalize(list) {

        return (Array.isArray(list) ? list : [])
            .filter((entry) => entry && typeof entry.query === "string" && entry.query)
            .map((entry) => ({
                query: entry.query,
                time: Number(entry.time) || 0
            }));
    }


    // ---------- Browser fallback (localStorage) ----------

    function readLocal() {

        try {
            return normalize(JSON.parse(localStorage.getItem(STORAGE_KEY) || "[]"));
        } catch (error) {
            return [];
        }
    }


    function writeLocal(list) {

        try {
            localStorage.setItem(STORAGE_KEY, JSON.stringify(list.slice(0, MAX_ENTRIES)));
        } catch (error) {
            // Storage can be unavailable: history just is not remembered.
        }
    }


    // ---------- Loading and notifying ----------

    async function load() {

        const response = await window.CrowAPI.historyList();

        // null = no native backend, so use the browser storage.
        if (response === null) {
            return readLocal();
        }

        return response.success ? normalize(response.entries) : [];
    }


    async function refresh() {

        latest = await load();

        listeners.forEach((listener) => listener(latest));

        return latest;
    }


    // Only reload when someone is showing the list.
    async function refreshIfWatched() {

        if (listeners.size > 0) {
            await refresh();
        }
    }


    // ---------- Changes ----------

    async function add(query) {

        const text = clean(query);

        if (!text) {
            return;
        }

        const response = await window.CrowAPI.historyAdd(text);

        if (response === null) {

            const list = readLocal().filter((entry) => entry.query !== text);

            list.unshift({ query: text, time: Math.floor(Date.now() / 1000) });

            writeLocal(list);
        }

        await refreshIfWatched();
    }


    async function remove(query) {

        const response = await window.CrowAPI.historyRemove(query);

        if (response === null) {
            writeLocal(readLocal().filter((entry) => entry.query !== query));
        }

        await refreshIfWatched();
    }


    async function clear() {

        const response = await window.CrowAPI.historyClear();

        if (response === null) {
            writeLocal([]);
        }

        await refreshIfWatched();
    }


    function subscribe(listener) {

        listeners.add(listener);

        if (latest) {
            listener(latest);
        } else {
            refresh();
        }

        return () => listeners.delete(listener);
    }


    window.CrowHistory = {
        list: load,
        add,
        remove,
        clear,
        subscribe
    };

})();
