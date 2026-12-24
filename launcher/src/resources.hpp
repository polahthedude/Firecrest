#pragma once

#include "http.hpp"
#include "result.hpp"

#include <cstddef>

namespace launcher {

// Something carried in the program itself (an RCDATA resource): the page, the consoles' programs, the data tables.
struct Blob {
    const unsigned char* data = nullptr;
    std::size_t size = 0;
    [[nodiscard]] bool empty() const { return data == nullptr || size == 0; }
};
[[nodiscard]] Blob embeddedResource(const wchar_t* name);  // empty in a program built without it (the tests)

// The Microsoft Edge WebView2 runtime, which shows the window's page. Windows 11 and an up-to-date Windows 10 have it.
[[nodiscard]] bool webView2RuntimeInstalled();
[[nodiscard]] Result<bool> installWebView2Runtime(HttpClient& http);

}  // namespace launcher
