#pragma once

#include "resources.hpp"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

namespace launcher {

struct WebHostOptions {
    std::wstring title = L"Firecrest Builder";
    int clientWidth = 900;   // in 96-dpi pixels: scaled for the monitor
    int clientHeight = 800;
    bool devtools = false;    // F12 / right click -> Inspect
    bool offscreen = false;   // the window sits outside every screen and never takes focus: for --screenshot, so a test run disturbs nobody
};

// The builder's window and the web view in it.
//
// The web view is Microsoft Edge WebView2: the browser engine Windows already has (it is part of Windows 11 and of Windows 10 since 2022 and
// updates itself), loaded through a 190 KB loader DLL carried in this exe. No browser is bundled. The UI page is a single html file
// carried in the exe too and answered from memory to requests for https://falcon.builder/, so there is nothing to read from disk.
// JavaScript talks to C++ with window.chrome.webview.postMessage(string) and hears back through the "message" event.
//
// Everything here runs on the thread that made it, except post() and close(), which any thread may call.
class WebHost {
public:
    struct Callbacks {
        std::function<void(const std::string&, const std::filesystem::path& dropped)> onMessage;  // a string from the page, and the file dropped on it
        std::function<void()> onPageLoaded;
    };

    WebHost(HINSTANCE instance, WebHostOptions options, Callbacks callbacks, Blob page, Blob loaderDll);
    ~WebHost();
    WebHost(const WebHost&) = delete;
    WebHost& operator=(const WebHost&) = delete;

    // Makes the window at once (so there is something on screen while the web view starts) and the web view in the background.
    bool create();
    int run();  // the message loop; returns the exit code

    void post(const std::string& message);  // to the page, any thread
    void close();                            // any thread
    // Runs `fn` on the UI thread after `milliseconds` (UI thread only).
    void after(unsigned milliseconds, std::function<void()> fn);
    // The page as a PNG (UI thread). `done(true)` once written.
    void capture(const std::filesystem::path& file, std::function<void(bool)> done);

    [[nodiscard]] bool pageLoaded() const { return loaded_.load(); }
    [[nodiscard]] HWND window() const { return hwnd_; }

private:
    struct Impl;
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);

    HINSTANCE instance_;
    WebHostOptions options_;
    Callbacks callbacks_;
    Blob page_;
    Blob loaderDll_;
    HWND hwnd_ = nullptr;
    std::atomic<bool> loaded_{false};
    std::unique_ptr<Impl> impl_;
    std::unordered_map<UINT_PTR, std::function<void()>> timers_;
    UINT_PTR nextTimer_ = 1;
};

}  // namespace launcher
