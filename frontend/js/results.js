const PAGE_SIZE = 5;

const searchForm = document.getElementById("search-form");
const queryInput = document.getElementById("query-input");

const resultsContainer = document.getElementById("results-container");
const searchStatus = document.getElementById("search-status");
const pagerElement = document.getElementById("pager");

let allResults = [];
let currentPage = 1;
let statusSuffix = "";
let hitLimit = false;
let latestSearchId = 0;


// ---------- Start-up ----------

// Read the query passed from the Home page.
const initialQuery =
    new URLSearchParams(window.location.search).get("q") || "";

queryInput.value = initialQuery;

if (initialQuery.trim()) {
    performSearch(initialQuery);
} else {
    showNotice("Type a query to search.");
}


// ---------- Events ----------

// Search again when the user submits the form.
searchForm.addEventListener("submit", (event) => {

    event.preventDefault();

    const query = queryInput.value.trim();

    if (!query) {
        return;
    }

    // Update the URL without reloading the page.
    window.history.pushState(
        {}, "", `results.html?q=${encodeURIComponent(query)}`
    );

    performSearch(query);
});


// Back / Forward: run the search that matches the URL.
window.addEventListener("popstate", () => {

    const query =
        new URLSearchParams(window.location.search).get("q") || "";

    queryInput.value = query;

    if (query.trim()) {
        performSearch(query);
    } else {
        showNotice("Type a query to search.");
    }
});


// ---------- Searching ----------

async function performSearch(query) {

    const searchId = ++latestSearchId;
    const started = performance.now();

    document.title = `${query} - Crow`;

    resultsContainer.replaceChildren();
    searchStatus.textContent = "";
    pagerElement.hidden = true;

    showNotice("Searching...");

    try {

        const response = await window.CrowAPI.search(query);

        // A newer search has started: drop this answer.
        if (searchId !== latestSearchId) {
            return;
        }

        if (!response.success) {
            throw new Error(response.error || "Search failed.");
        }

        // Remember the search (shown in the History window on the home page).
        if (window.CrowHistory) {
            window.CrowHistory.add(query).catch(() => {});
        }

        // Prefer the engine's own timing; fall back to the round trip.
        const seconds = typeof response.elapsed_ms === "number"
            ? response.elapsed_ms / 1000
            : (performance.now() - started) / 1000;

        statusSuffix = `(${seconds.toFixed(3)} seconds)`;

        allResults = response.results || [];

        // The backend asked for at most `limit` results; hitting it
        // means there may be more matches than are shown.
        hitLimit = Boolean(response.limit) && allResults.length >= response.limit;

        if (allResults.length === 0) {
            showNotice("No results found.");
            return;
        }

        showPage(1);

    }
    catch (error) {

        if (searchId !== latestSearchId) {
            return;
        }

        showNotice(error.message);
    }
}


// ---------- Rendering ----------

// Show a single message in place of the results.
function showNotice(message) {

    const notice = document.createElement("div");
    notice.className = "notice box";
    notice.textContent = message;

    resultsContainer.replaceChildren(notice);

    searchStatus.textContent = "";
    pagerElement.hidden = true;
}


function showPage(page) {

    const pageCount = Math.ceil(allResults.length / PAGE_SIZE);

    currentPage = Math.min(Math.max(page, 1), pageCount);

    const start = (currentPage - 1) * PAGE_SIZE;
    const slice = allResults.slice(start, start + PAGE_SIZE);

    resultsContainer.replaceChildren(
        ...slice.map((result) => window.CrowResultCard.create(result))
    );

    const count = allResults.length;
    const noun = count === 1 ? "result" : "results";

    searchStatus.textContent = hitLimit
        ? `Top ${count} ${noun} ${statusSuffix}`
        : `${count} ${noun} ${statusSuffix}`;

    window.CrowPager.render(pagerElement, {
        page: currentPage,
        pageCount: pageCount,
        onChange: showPage
    });

    window.scrollTo(0, 0);
}
