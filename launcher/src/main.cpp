// Falcon Builder: makes Falcon for a console from the player's own copy of the game. The window is a web view with one page (ui/index.html);
// everything it can ask for is in app.hpp.
//
// Without a window:   FalconBuilder --build wii | 3ds --out <file.zip | folder> | --wifi <address | auto> [--legacy4j <mod.jar>] [--jar <client.jar>]
//                     what it does goes to the log (and to stderr with FALCON_LAUNCHER_LOG_STDERR); exit code 0 when it is built
// For development:    --screenshot <file.png> [--wait <ms>]   draws the window unseen, saves it, exits
//                     --devtools          F12 and the page's context menu
#include "app.hpp"
#include "util.hpp"
#include "webview_host.hpp"

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <memory>

namespace {

using namespace launcher;
namespace fs = std::filesystem;

struct Args {
    std::wstring build, out, wifi, legacy4j, jar, screenshot;
    int wait = 1500;
    bool devtools = false, music = true;
};

Args parseArgs() {
    Args args;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv != nullptr && i < argc; ++i) {
        const std::wstring a = argv[i];
        const auto value = [&](std::wstring& to) { if (i + 1 < argc) to = argv[++i]; };
        std::wstring wait;
        if (a == L"--build") value(args.build);
        else if (a == L"--out") value(args.out);
        else if (a == L"--wifi") value(args.wifi);
        else if (a == L"--no-music") args.music = false;
        else if (a == L"--legacy4j") value(args.legacy4j);
        else if (a == L"--jar") value(args.jar);
        else if (a == L"--screenshot") value(args.screenshot);
        else if (a == L"--wait") value(wait), args.wait = _wtoi(wait.c_str());
        else if (a == L"--devtools") args.devtools = true;
    }
    if (argv != nullptr) LocalFree(argv);
    return args;
}

std::optional<fs::path> pickPath(HWND owner, const std::string& what) {
    const bool save = what == "zip", folder = what == "folder" || what == "card";
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileDialog, reinterpret_cast<void**>(&dialog)))) return std::nullopt;
    const COMDLG_FILTERSPEC jar[] = {{L"Minecraft client (.jar)", L"*.jar"}}, mod[] = {{L"Legacy4J mod (.jar)", L"*.jar"}}, zip[] = {{L"Zip archive", L"*.zip"}};
    if (what == "pack") dialog->SetFileTypes(1, zip);
    if (what == "jar") dialog->SetFileTypes(1, jar);
    if (what == "legacy4j") dialog->SetFileTypes(1, mod);
    if (save) dialog->SetFileTypes(1, zip), dialog->SetDefaultExtension(L"zip"), dialog->SetFileName(L"Firecrest.zip");
    dialog->SetTitle(what == "jar" ? L"Choose the client .jar" : what == "legacy4j" ? L"Choose the Legacy4J mod's .jar" : save ? L"Save the game as" : what == "card" ? L"Choose your SD card" : what == "pack" ? L"Choose the pack's .zip" : L"Choose the SD card or a folder");
    if (folder) {
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS);
    }
    std::optional<fs::path> chosen;
    IShellItem* item = nullptr;
    PWSTR name = nullptr;
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) chosen = fs::path(name);
        CoTaskMemFree(name);
        item->Release();
    }
    dialog->Release();
    return chosen;
}

int buildOnly(App& app, const Args& args) {
    const bool n3ds = args.build == L"3ds";
    if ((!n3ds && args.build != L"wii") || (args.out.empty() && (!n3ds || args.wifi.empty()))) return 2;
    App::Choices choices;
    choices.console = n3ds ? "3ds" : "wii", choices.address = args.wifi == L"auto" ? "" : narrow(args.wifi), choices.music = args.music;
    choices.legacy4j = args.legacy4j, choices.jar = args.jar, choices.output = args.out;
    return app.buildNow(choices) ? 0 : 1;
}

// The page is up: call `then`, or give up after 20 s.
void whenLoaded(WebHost& host, const std::function<void()>& then, int waited = 0) {
    if (host.pageLoaded() || waited > 20000) return then();
    host.after(100, [&host, then, waited] { whenLoaded(host, then, waited + 100); });
}

int run(HINSTANCE instance, const Args& args) {
    logLine("Firecrest Builder " FALCON_LAUNCHER_VERSION " starting");
    const std::unique_ptr<HttpClient> http = makeSystemHttpClient("FirecrestBuilder/" FALCON_LAUNCHER_VERSION);
    AppOptions options{embeddedResource(L"WII_GAME"), embeddedResource(L"WII_CHANNEL"), embeddedResource(L"N3DS_GAME"), embeddedResource(L"GAME_TABLES"), embeddedResource(L"PC_GAME")};
    if (!args.build.empty()) {
        App app(*http, options, {});
        return buildOnly(app, args);
    }

    const bool unseen = !args.screenshot.empty();
    const HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\FirecrestBuilderSingleInstance");
    if (!unseen && GetLastError() == ERROR_ALREADY_EXISTS) {  // (a second start brings the first to the front)
        if (HWND other = FindWindowW(L"FirecrestBuilderWindow", nullptr)) ShowWindow(other, SW_RESTORE), SetForegroundWindow(other);
        return 0;
    }
    // The web view needs the WebView2 runtime. Nearly every PC has it; if this one does not, the player is asked and it is installed first.
    if (!webView2RuntimeInstalled()) {
        if (MessageBoxW(nullptr, L"Firecrest Builder shows its window with the Microsoft Edge WebView2 runtime, which this PC does not have yet.\n\nInstall it now? (A small download from Microsoft.)",
                        L"Firecrest Builder", MB_YESNO | MB_ICONQUESTION) != IDYES) return 1;
        if (const auto installed = installWebView2Runtime(*http); !installed) {
            MessageBoxW(nullptr, widen(installed.error.message).c_str(), L"Firecrest Builder", MB_ICONERROR);
            return 1;
        }
    }

    std::unique_ptr<App> app;
    WebHostOptions hostOptions;
    hostOptions.devtools = args.devtools;
    hostOptions.offscreen = unseen;
    WebHost host(instance, hostOptions, {[&](const std::string& message, const fs::path& dropped) { if (app) app->handle(message, dropped); }, {}}, embeddedResource(L"BUILDER_UI"), embeddedResource(L"WEBVIEW2_LOADER"));
    AppHooks hooks;
    hooks.emit = [&](const std::string& state) { host.post(state); };
    hooks.pick = [&](const std::string& what) { return pickPath(host.window(), what); };
    hooks.cards = findCards;
    app = std::make_unique<App>(*http, options, hooks);
    if (!host.create()) return 1;
    app->start();

    if (!args.screenshot.empty()) {
        whenLoaded(host, [&] {
            host.after(static_cast<unsigned>(args.wait), [&] { host.capture(args.screenshot, [&](bool ok) { logLine(ok ? "screenshot saved" : "no screenshot"), host.close(); }); });
        });
    }
    const int code = host.run();
    app.reset();  // (ends the work in hand before the window's object goes)
    if (single != nullptr) CloseHandle(single);
    logLine("Firecrest Builder closed, exit code " + std::to_string(code));
    return code;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) { return run(instance, parseArgs()); }
