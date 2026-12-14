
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
    }

};
