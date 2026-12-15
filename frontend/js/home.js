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


// Any element with data-query (Categories, Trending) searches that text.
document.addEventListener("click", (event) => {

    const target = event.target.closest("[data-query]");

    if (!target) {
        return;
    }

    event.preventDefault();

    goSearch(target.dataset.query);
});


// Tabs: only the active look changes for now.
// Searching is still web-only, so the other tabs do nothing yet.
const tabs = document.querySelectorAll(".tabs .tab");

tabs.forEach((tab) => {

    tab.addEventListener("click", () => {

        tabs.forEach((other) => {
            const active = other === tab;
            other.classList.toggle("is-active", active);
            other.setAttribute("aria-selected", String(active));
        });

    });

});
