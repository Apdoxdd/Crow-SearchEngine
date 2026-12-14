
const searchForm = document.getElementById("search-form");
const queryInput = document.getElementById("query-input");

searchForm.addEventListener("submit", (event) => {

    event.preventDefault();

    const query = queryInput.value.trim();

    if (!query) {
        return;
    }

    // Navigate to the results page and pass the query.
    const resultsUrl =
        `results.html?q=${encodeURIComponent(query)}`;

    window.location.href = resultsUrl;

});
