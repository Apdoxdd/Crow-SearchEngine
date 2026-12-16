window.CrowAPI = {

    async search(query) {

        // Check whether the native C++ binding exists.
        if (typeof window.crowSearch !== "function") {
            throw new Error(
                "The C++ search binding is not connected yet."
            );
        }

        // Call the native C++ function.
        const response = await window.crowSearch(query);

        // The C++ binding will return a JSON string.
        return typeof response === "string"
            ? JSON.parse(response)
            : response;
    },


    // Open a link in the system browser (desktop app only).
    // Resolves to true when the app handled it, false otherwise.
    async openUrl(url) {

        if (typeof window.crowOpenUrl !== "function") {
            return false;
        }

        const response = await window.crowOpenUrl(url);

        const parsed = typeof response === "string"
            ? JSON.parse(response)
            : response;

        return Boolean(parsed && parsed.success);
    }

};
