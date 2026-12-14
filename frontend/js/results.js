
const searchForm = document.getElementById("search-form");
const queryInput = document.getElementById("query-input");

const resultsContainer =
    document.getElementById("results-container");

const searchStatus =
    document.getElementById("search-status");


// Read the query passed from the Home page.
const params = new URLSearchParams(window.location.search);

const initialQuery = params.get("q") || "";

queryInput.value = initialQuery;


// Search when the page first opens.
if (initialQuery.trim()) {
    performSearch(initialQuery);
}


// Search again when the user submits the form.
searchForm.addEventListener("submit", (event) => {

    event.preventDefault();

    const query = queryInput.value.trim();

    if (!query) {
        return;
    }

    // Update the URL without reloading the page.
    const newUrl =
        `results.html?q=${encodeURIComponent(query)}`;

    window.history.pushState({}, "", newUrl);

    performSearch(query);

});


async function performSearch(query) {

    resultsContainer.replaceChildren();

    searchStatus.textContent = "Searching...";

    try {

        const response = await window.CrowAPI.search(query);

        if (!response.success) {
            throw new Error(response.error || "Search failed.");
        }

        renderResults(response.results);

    }
    catch (error) {

        searchStatus.textContent = error.message;

    }

}


function renderResults(results) {

    resultsContainer.replaceChildren();

    if (!results || results.length === 0) {

        searchStatus.textContent = "No results found.";

        return;
    }

    searchStatus.textContent =
        `Found ${results.length} results.`;

    results.forEach((result) => {

        const card = document.createElement("article");
        card.className = "result-card";

        const title = document.createElement("h3");

        const link = document.createElement("a");
        link.textContent = result.title || result.url;
        link.href = result.url;
        link.target = "_blank";
        link.rel = "noopener noreferrer";

        title.appendChild(link);

        const url = document.createElement("p");
        url.className = "result-url";
        url.textContent = result.url;

        const score = document.createElement("p");
        score.className = "result-score";
        score.textContent = `Score: ${result.score}`;

        card.append(title, url, score);

        resultsContainer.appendChild(card);

    });

}
