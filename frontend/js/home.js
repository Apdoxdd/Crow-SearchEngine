const searchForm = document.getElementById("search-form");


// Go to the results page for a query.
function goSearch(query) {

    const trimmed = query.trim();

    if (!trimmed) {
        return;
    }

    window.location.href =
        `results.html?q=${encodeURIComponent(trimmed)}`;
}


// Search box submit.
searchForm.addEventListener("submit", (event) => {

    event.preventDefault();

    // Look the input up now: search-bar.js creates it.
    const queryInput = document.getElementById("query-input");

    goSearch(queryInput.value);
});


// Any element with data-query (History, Trending) searches that text.
document.addEventListener("click", (event) => {

    const target = event.target.closest("[data-query]");

    if (!target) {
        return;
    }

    event.preventDefault();

    goSearch(target.dataset.query);
});


// Tabs: Web is the one that works. AI Overview is not built yet, so it
// opens a "Coming soon!" box and Web stays selected.
const aiOverviewTab = document.getElementById("ai-overview-tab");

if (aiOverviewTab) {

    aiOverviewTab.addEventListener("click", () => {

        window.CrowDialog.alert({
            title: "AI Overview",
            heading: "Coming soon!",
            message: "AI Overview isn't ready yet. Check back in a future update."
        });
    });
}
