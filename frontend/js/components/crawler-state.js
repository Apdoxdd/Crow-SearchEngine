// crawler-state.js - the one place that knows the crawler's status.
//
//   CrowCrawler.get()             last known status, or null before the first answer
//   CrowCrawler.set(true|false)   turn discovery on or off; resolves to the new status
//   CrowCrawler.subscribe(fn)     fn(status) now (if known) and on every change;
//                                 returns a function that unsubscribes
//   CrowCrawler.refresh()         ask the backend right now
//
// A status looks like:
//   { available: true, state: "stopped" | "running" | "stopping",
//     documents: 123, dbBytes: 4567890, error: "" }
//   { available: false, ... }  = no native binding (plain browser preview)
//
// Every change is also announced as a "crow:crawler-state" event on document.
// The backend is polled while the page is visible and someone is listening.

(function () {
    "use strict";

    const POLL_MS = 3000;
    const POLL_STOPPING_MS = 1000;

    const UNAVAILABLE = {
        available: false,
        state: "stopped",
        documents: 0,
        dbBytes: 0,
        error: ""
    };

    const listeners = new Set();

    let status = null;
    let timer = null;
    let refreshing = false;


    // Turn the backend's JSON into the shape described above.
    function normalize(response) {

        return {
            available: true,
            state: ["running", "stopping"].includes(response.state)
                ? response.state
                : "stopped",
            documents: Number(response.documents) || 0,
            dbBytes: Number(response.db_bytes) || 0,
            error: response.success ? "" : String(response.error || "")
        };
    }


    function publish(next) {

        status = next;

        listeners.forEach((listener) => listener(status));

        document.dispatchEvent(
            new CustomEvent("crow:crawler-state", { detail: status })
        );
    }


    // Keep the last known numbers and attach an error message.
    function publishError(message) {

        const base = status && status.available
            ? status
            : { ...UNAVAILABLE, available: true };

        publish({ ...base, error: message });
    }


    function schedule() {

        clearTimeout(timer);
        timer = null;

        // Nothing to update while nobody listens or the page is hidden.
        if (listeners.size === 0 || document.hidden) {
            return;
        }

        const delay = status && status.state === "stopping"
            ? POLL_STOPPING_MS
            : POLL_MS;

        timer = setTimeout(refresh, delay);
    }


    async function refresh() {

        if (refreshing) {
            return;
        }

        refreshing = true;

        try {

            const response = await window.CrowAPI.crawlerStatus();

            publish(response ? normalize(response) : UNAVAILABLE);

        } catch (error) {

            publishError(error.message);

        } finally {

            refreshing = false;
            schedule();
        }
    }


    async function set(enabled) {

        try {

            const response = await window.CrowAPI.setCrawler(enabled);

            publish(normalize(response));

        } catch (error) {

            publishError(error.message);
        }

        schedule();

        return status;
    }


    function subscribe(listener) {

        listeners.add(listener);

        if (status) {
            listener(status);
            schedule();
        } else {
            refresh();
        }

        return () => {
            listeners.delete(listener);
            schedule();
        };
    }


    // Catch up right away when the window becomes visible again.
    document.addEventListener("visibilitychange", () => {

        if (document.hidden) {
            schedule();
        } else if (listeners.size > 0) {
            refresh();
        }
    });


    window.CrowCrawler = {
        get: () => status,
        set,
        subscribe,
        refresh
    };

})();
