#include "resources.hpp"

#include <windows.h>

#include <filesystem>
#include <string>

namespace launcher {

namespace fs = std::filesystem;

Blob embeddedResource(const wchar_t* name) {
    HRSRC found = FindResourceW(nullptr, name, RT_RCDATA);
    if (found == nullptr) return {};
    HGLOBAL loaded = LoadResource(nullptr, found);
    if (loaded == nullptr) return {};
    return Blob{static_cast<const unsigned char*>(LockResource(loaded)), static_cast<std::size_t>(SizeofResource(nullptr, found))};
}

bool webView2RuntimeInstalled() {
    // Where the Evergreen runtime registers its version (per machine, 32-bit view, and per user).
    static const wchar_t* kKey = L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    static const wchar_t* kKeyWow = L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    const struct {
        HKEY root;
        const wchar_t* key;
    } places[] = {{HKEY_LOCAL_MACHINE, kKeyWow}, {HKEY_LOCAL_MACHINE, kKey}, {HKEY_CURRENT_USER, kKey}};
    for (const auto& p : places) {
        wchar_t version[64] = {};
        DWORD size = sizeof(version);
        if (RegGetValueW(p.root, p.key, L"pv", RRF_RT_REG_SZ, nullptr, version, &size) == ERROR_SUCCESS && version[0] != L'\0' && std::wstring(version) != L"0.0.0.0") return true;
    }
    return false;
}

Result<bool> installWebView2Runtime(HttpClient& http) {
    using R = Result<bool>;
    // Microsoft's own bootstrapper (about 1.7 MB): it downloads and installs the current runtime.
    const fs::path installer = fs::temp_directory_path() / "MicrosoftEdgeWebview2Setup.exe";
    const HttpResponse r = http.download("https://go.microsoft.com/fwlink/p/?LinkId=2124703", installer, nullptr, nullptr);
    if (!r.ok()) return R::fail("network", "Could not download the Microsoft Edge WebView2 installer: " + (r.error.empty() ? "status " + std::to_string(r.status) : r.error));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring command = L"\"" + installer.wstring() + L"\" /silent /install";
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return R::fail("install", "Could not start the WebView2 installer.");
    const DWORD waited = WaitForSingleObject(pi.hProcess, 5 * 60 * 1000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::error_code ec;
    fs::remove(installer, ec);
    if (waited != WAIT_OBJECT_0 || !webView2RuntimeInstalled()) return R::fail("install", "The WebView2 runtime did not install (exit code " + std::to_string(code) + ").");
    return R::success(true);
}

}  // namespace launcher
