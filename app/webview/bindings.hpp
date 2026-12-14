
#pragma once

#include "engine.hpp"
#include <webview.h>

// Register the JavaScript functions exposed by the application.
void registerBindings(webview::webview& w, engine& eng);
