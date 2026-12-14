#include "webview_app.hpp"
#include "bindings.hpp"

#include <webview/webview.h>

#include <filesystem>
#include <iostream>
#include <stdexcept>

void runWebView(engine& eng)
{
    // Create the native WebView window.
    webview::webview w(true, nullptr);

    w.set_title("Crow Search Engine");
    w.set_size(1100, 750, WEBVIEW_HINT_NONE);

    // Register JavaScript <-> C++ communication.
    registerBindings(w, eng);

    // Locate the frontend home page.
    const std::filesystem::path homePage =
        std::filesystem::path(CROW_SOURCE_DIR) /
        "frontend/pages/home.html";

    if (!std::filesystem::exists(homePage))
    {
        throw std::runtime_error(
            "Frontend home page not found: " + homePage.string()
        );
    }

    // Convert the local file path into a file URL.
    const std::string pageUrl =
        "file://" + std::filesystem::absolute(homePage).generic_string();

    // Load the Home page.
    w.navigate(pageUrl);

    // Start the WebView event loop.
    w.run();
}