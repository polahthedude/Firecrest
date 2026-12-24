#include "webview_host.hpp"

#include "com.hpp"
#include "util.hpp"

#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <dwmapi.h>

namespace launcher {

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_POST = WM_APP + 1;  // lParam: a std::string* for the page
constexpr wchar_t kWindowClass[] = L"FirecrestBuilderWindow";
constexpr wchar_t kOrigin[] = L"https://falcon.builder/";
constexpr COLORREF kBackground = RGB(32, 36, 31);  // the page's (ui/index.html), until it is there

// Memory-lean browser settings: the UI is one small page, so it gets one renderer, the GPU work done inside the browser process, and none of
// the browser's background services (updates, sync, translation, predictive networking ...).
constexpr wchar_t kBrowserArguments[] =
    L"--disable-features=msSmartScreenProtection,Translate,msEdgeTranslate,AutofillServerCommunication,OptimizationHints,MediaRouter,msWebOOUI,msPdfOOUI,msEdgeShopping "
    L"--disable-background-networking --disable-component-update --disable-sync --disable-default-apps --disable-extensions --no-first-run "
    L"--renderer-process-limit=1 --in-process-gpu";

HRESULT copyString(const std::wstring& text, LPWSTR* out) {
    if (out == nullptr) return E_POINTER;
    *out = static_cast<LPWSTR>(CoTaskMemAlloc((text.size() + 1) * sizeof(wchar_t)));
    if (*out == nullptr) return E_OUTOFMEMORY;
    std::memcpy(*out, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    return S_OK;
}

// The options WebView2 takes when it starts (the SDK's own class needs Microsoft's WRL).
class EnvironmentOptions final : public ICoreWebView2EnvironmentOptions {
public:
    explicit EnvironmentOptions(std::wstring arguments) : arguments_(std::move(arguments)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IidOf<ICoreWebView2EnvironmentOptions>::value)) {
            *out = static_cast<ICoreWebView2EnvironmentOptions*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override { return copyString(arguments_, value); }
    HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR value) override {
        arguments_ = value != nullptr ? value : L"";
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override { return copyString(language_, value); }
    HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR value) override {
        language_ = value != nullptr ? value : L"";
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override { return copyString(L"110.0.0.0", value); }
    HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
        if (allow == nullptr) return E_POINTER;
        *allow = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }

private:
    std::atomic<ULONG> refs_{1};
    std::wstring arguments_;
    std::wstring language_ = L"en-US";
};

using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

}  // namespace

struct WebHost::Impl {
    HMODULE loader = nullptr;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> view;
    bool suspended = false;
    bool comInitialised = false;
};

WebHost::WebHost(HINSTANCE instance, WebHostOptions options, Callbacks callbacks, Blob page, Blob loaderDll)
    : instance_(instance), options_(std::move(options)), callbacks_(std::move(callbacks)), page_(page), loaderDll_(loaderDll), impl_(std::make_unique<Impl>()) {}

WebHost::~WebHost() {
    impl_->controller.reset();
    impl_->view.reset();
    impl_->environment.reset();
    if (impl_->comInitialised) CoUninitialize();
}

bool WebHost::create() {
    impl_->comInitialised = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &WebHost::windowProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(kBackground);
    wc.lpszClassName = kWindowClass;
    wc.hIcon = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&wc);

    const UINT dpi = GetDpiForSystem();
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;  // (one size: the page is designed for it, and scrolls when it must)
    // (The capture mode of tests and screenshots: a window in the normal place but see-through, click-through and never active, so that the page believes it is shown and runs at full speed; far off-screen it is treated as hidden.)
    const DWORD exStyle = options_.offscreen ? (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT) : 0;
    RECT work{}, frame{0, 0, MulDiv(options_.clientWidth, static_cast<int>(dpi), 96), MulDiv(options_.clientHeight, static_cast<int>(dpi), 96)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, dpi);
    const int width = frame.right - frame.left, height = std::min(frame.bottom - frame.top, work.bottom - work.top);
    const int x = work.left + ((work.right - work.left) - width) / 2, y = work.top + ((work.bottom - work.top) - height) / 2;
    hwnd_ = CreateWindowExW(exStyle, kWindowClass, options_.title.c_str(), style, x, y, width, height, nullptr, nullptr, instance_, this);
    if (hwnd_ == nullptr) return false;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));  // (a dark title bar, as the page)

    if (options_.offscreen) SetLayeredWindowAttributes(hwnd_, 0, 1, LWA_ALPHA);
    ShowWindow(hwnd_, options_.offscreen ? SW_SHOWNOACTIVATE : SW_SHOW);
    UpdateWindow(hwnd_);

    // The web view: the loader DLL is carried in this exe and put in the data folder once.
    fs::path dll = dataRoot() / "bin" / "WebView2Loader.dll";
    if (!loaderDll_.empty()) {
        std::error_code ec;
        if (!fs::exists(dll, ec) || fs::file_size(dll, ec) != loaderDll_.size) {
            writeFileAtomic(dll, std::string_view(reinterpret_cast<const char*>(loaderDll_.data), loaderDll_.size));
        }
    } else {
        wchar_t self[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
        dll = fs::path(self).parent_path() / "WebView2Loader.dll";
    }
    impl_->loader = LoadLibraryW(dll.c_str());
    logLine("web view loader loaded after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
    const auto createEnvironment = impl_->loader != nullptr ? reinterpret_cast<CreateEnvironmentFn>(reinterpret_cast<void*>(GetProcAddress(impl_->loader, "CreateCoreWebView2EnvironmentWithOptions"))) : nullptr;
    if (createEnvironment == nullptr) {
        logLine("cannot load the WebView2 loader from " + narrow(dll.wstring()));
        MessageBoxW(hwnd_, L"The web view could not be loaded (WebView2Loader.dll).", L"Firecrest Builder", MB_ICONERROR);
        return false;
    }

    std::wstring arguments = kBrowserArguments;
    if (const wchar_t* extra = _wgetenv(L"FALCON_LAUNCHER_BROWSER_ARGS")) arguments = extra;  // (to try other settings)
    if (options_.offscreen) {  // (the window is under everything else: keep Chromium from deciding it is hidden)
        const std::size_t at = arguments.find(L"--disable-features=");
        if (at != std::wstring::npos) arguments.insert(at + std::wcslen(L"--disable-features="), L"CalculateNativeWinOcclusion,");
        else arguments += L" --disable-features=CalculateNativeWinOcclusion";
    }
    ComPtr<ICoreWebView2EnvironmentOptions> envOptions;
    envOptions.attach(new EnvironmentOptions(arguments));
    // (Test and screenshot runs use a profile of their own: one that is already open in the player's builder cannot be opened again with other settings.)
    const fs::path profile = dataRoot() / (options_.offscreen ? "webview-test" : "webview");
    std::error_code ec;
    fs::create_directories(profile, ec);

    auto onEnvironment = makeHandler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>(
        [this](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
            if (FAILED(result) || environment == nullptr) {
                logLine("the WebView2 environment could not be created: " + std::to_string(static_cast<unsigned long>(result)));
                MessageBoxW(hwnd_, L"The Microsoft Edge WebView2 runtime could not be started.", L"Firecrest Builder", MB_ICONERROR);
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                return S_OK;
            }
            impl_->environment.set(environment);
            logLine("web view environment ready after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
            auto onController = makeHandler<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>(
                [this](HRESULT controllerResult, ICoreWebView2Controller* controller) -> HRESULT {
                    if (FAILED(controllerResult) || controller == nullptr) {
                        logLine("the WebView2 controller could not be created: " + std::to_string(static_cast<unsigned long>(controllerResult)));
                        // (seen when Windows runs this file with low rights, a label it takes from the folder it was built in: nothing can be written then)
                        const std::wstring text = L"The window could not be started. Firecrest Builder may not be allowed to write to its folder:\n" + dataRoot().wstring() +
                                                  L"\n\nIf you built it yourself, see \"It closes at once\" in launcher/README.md.";
                        if (!options_.offscreen) MessageBoxW(hwnd_, text.c_str(), L"Firecrest Builder", MB_ICONERROR);
                        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                        return S_OK;
                    }
                    impl_->controller.set(controller);
                    logLine("web view controller ready after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
                    controller->get_CoreWebView2(impl_->view.put());
                    ICoreWebView2* view = impl_->view.get();

                    ComPtr<ICoreWebView2Settings> settings;
                    view->get_Settings(settings.put());
                    if (settings) {
                        settings->put_IsScriptEnabled(TRUE);
                        settings->put_IsWebMessageEnabled(TRUE);
                        settings->put_AreDefaultScriptDialogsEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                        settings->put_IsBuiltInErrorPageEnabled(FALSE);
                        settings->put_AreDevToolsEnabled(options_.devtools ? TRUE : FALSE);
                        settings->put_AreDefaultContextMenusEnabled(options_.devtools ? TRUE : FALSE);
                        if (auto settings3 = settings.as<ICoreWebView2Settings3>()) settings3->put_AreBrowserAcceleratorKeysEnabled(options_.devtools ? TRUE : FALSE);
                    }
                    if (auto controller2 = impl_->controller.as<ICoreWebView2Controller2>()) controller2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 32, 36, 31});
                    RECT bounds{};
                    GetClientRect(hwnd_, &bounds);
                    controller->put_Bounds(bounds);
                    controller->put_IsVisible(TRUE);

                    EventRegistrationToken token{};
                    // The page is answered from memory.
                    view->AddWebResourceRequestedFilter(L"https://falcon.builder/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                    view->add_WebResourceRequested(
                        makeHandler<ICoreWebView2WebResourceRequestedEventHandler, ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs*>(
                            [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                ComPtr<ICoreWebView2WebResourceRequest> request;
                                args->get_Request(request.put());
                                LPWSTR uri = nullptr;
                                if (request) request->get_Uri(&uri);
                                std::wstring path = uri != nullptr ? uri : L"";
                                CoTaskMemFree(uri);
                                path = path.size() >= std::wcslen(kOrigin) ? path.substr(std::wcslen(kOrigin) - 1) : L"/";
                                path = path.substr(0, path.find_first_of(L"?#"));
                                ComPtr<ICoreWebView2WebResourceResponse> response;
                                if ((path == L"/" || path == L"/index.html") && !page_.empty()) {
                                    logLine("the page was asked for after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
                                    IStream* stream = SHCreateMemStream(page_.data, static_cast<UINT>(page_.size));
                                    impl_->environment->CreateWebResourceResponse(
                                        stream, 200, L"OK",
                                        L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                                        L"Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data: https://cdn.modrinth.com https://i.imgur.com https://imgur.com https://github.com https://*.githubusercontent.com; font-src data:; base-uri 'none'; form-action 'none'",
                                        response.put());
                                    if (stream != nullptr) stream->Release();
                                } else {
                                    impl_->environment->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", response.put());
                                }
                                if (response) args->put_Response(response.get());
                                return S_OK;
                            })
                            .get(),
                        &token);

                    // Messages from the page.
                    view->add_WebMessageReceived(
                        makeHandler<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*>(
                            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR source = nullptr;
                                args->get_Source(&source);
                                const bool ours = source != nullptr && std::wcsncmp(source, kOrigin, std::wcslen(kOrigin)) == 0;
                                CoTaskMemFree(source);
                                if (!ours) return S_OK;  // only the builder's own page may give orders
                                LPWSTR message = nullptr;
                                if (FAILED(args->TryGetWebMessageAsString(&message)) || message == nullptr) return S_OK;
                                const std::string request = narrow(message);
                                CoTaskMemFree(message);
                                // A file dropped on the page: only the web view knows its path, the page's script does not.
                                fs::path dropped;
                                ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> args2;
                                ComPtr<ICoreWebView2ObjectCollectionView> objects;
                                ComPtr<IUnknown> object;
                                if (SUCCEEDED(args->QueryInterface(IidOf<ICoreWebView2WebMessageReceivedEventArgs2>::value, reinterpret_cast<void**>(args2.put()))) && args2 &&
                                    SUCCEEDED(args2->get_AdditionalObjects(objects.put())) && objects && SUCCEEDED(objects->GetValueAtIndex(0, object.put())) && object) {
                                    LPWSTR path = nullptr;
                                    if (auto file = object.as<ICoreWebView2File>(); file && SUCCEEDED(file->get_Path(&path)) && path != nullptr) dropped = path;
                                    CoTaskMemFree(path);
                                }
                                // (after this event: a file dialog inside it would hold the web view up)
                                if (callbacks_.onMessage) after(1, [this, request, dropped] { callbacks_.onMessage(request, dropped); });
                                return S_OK;
                            })
                            .get(),
                        &token);

                    // Nothing but the builder's own page: links go to the system browser.
                    view->add_NavigationStarting(
                        makeHandler<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*>(
                            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                LPWSTR uri = nullptr;
                                args->get_Uri(&uri);
                                if (uri != nullptr && std::wcsncmp(uri, kOrigin, std::wcslen(kOrigin)) != 0) {
                                    args->put_Cancel(TRUE);
                                    openInBrowser(narrow(uri));
                                }
                                CoTaskMemFree(uri);
                                return S_OK;
                            })
                            .get(),
                        &token);
                    view->add_NewWindowRequested(
                        makeHandler<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs*>(
                            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                args->put_Handled(TRUE);
                                LPWSTR uri = nullptr;
                                args->get_Uri(&uri);
                                if (uri != nullptr) openInBrowser(narrow(uri));
                                CoTaskMemFree(uri);
                                return S_OK;
                            })
                            .get(),
                        &token);
                    view->add_NavigationCompleted(
                        makeHandler<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*>(
                            [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                                if (!loaded_.exchange(true)) {
                                    logLine("the page was loaded after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
                                    InvalidateRect(hwnd_, nullptr, TRUE);
                                    if (callbacks_.onPageLoaded) callbacks_.onPageLoaded();
                                }
                                return S_OK;
                            })
                            .get(),
                        &token);
                    // If the renderer dies the page is simply loaded again.
                    view->add_ProcessFailed(
                        makeHandler<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*>(
                            [this](ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                                args->get_ProcessFailedKind(&kind);
                                logLine("a web view process failed, kind " + std::to_string(static_cast<int>(kind)));
                                if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE) {
                                    loaded_ = false;
                                    sender->Reload();
                                }
                                return S_OK;
                            })
                            .get(),
                        &token);

                    logLine("navigating after " + std::to_string(static_cast<int>(millisSinceStart())) + " ms");
                    view->Navigate(L"https://falcon.builder/index.html");
                    return S_OK;
                });
            environment->CreateCoreWebView2Controller(hwnd_, onController.get());
            return S_OK;
        });
    const HRESULT started = createEnvironment(nullptr, profile.c_str(), envOptions.get(), onEnvironment.get());
    if (FAILED(started)) {
        logLine("CreateCoreWebView2EnvironmentWithOptions failed: " + std::to_string(static_cast<unsigned long>(started)));
        MessageBoxW(hwnd_, L"The Microsoft Edge WebView2 runtime is not available.", L"Firecrest Builder", MB_ICONERROR);
        return false;
    }
    return true;
}

int WebHost::run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void WebHost::post(const std::string& message) {
    if (hwnd_ != nullptr) PostMessageW(hwnd_, WM_POST, 0, reinterpret_cast<LPARAM>(new std::string(message)));
}

void WebHost::close() {
    if (hwnd_ != nullptr) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void WebHost::after(unsigned milliseconds, std::function<void()> fn) {
    const UINT_PTR id = nextTimer_++;
    timers_[id] = std::move(fn);
    SetTimer(hwnd_, id, milliseconds, nullptr);
}

void WebHost::capture(const fs::path& file, std::function<void(bool)> done) {
    if (!impl_->view) {
        done(false);
        return;
    }
    IStream* stream = nullptr;
    if (FAILED(SHCreateStreamOnFileW(file.c_str(), STGM_CREATE | STGM_WRITE, &stream)) || stream == nullptr) {
        done(false);
        return;
    }
    impl_->view->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, stream,
                                makeHandler<ICoreWebView2CapturePreviewCompletedHandler, HRESULT>([stream, done](HRESULT result) -> HRESULT {
                                    stream->Release();
                                    done(SUCCEEDED(result));
                                    return S_OK;
                                }).get());
}

LRESULT CALLBACK WebHost::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    WebHost* self = nullptr;
    if (message == WM_NCCREATE) {
        self = static_cast<WebHost*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<WebHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) return self->handle(message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT WebHost::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd_, &ps);
            RECT rc;
            GetClientRect(hwnd_, &rc);
            HBRUSH brush = CreateSolidBrush(kBackground);
            FillRect(dc, &rc, brush);
            DeleteObject(brush);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SIZE: {
            if (impl_->controller) {
                if (wParam == SIZE_MINIMIZED) {
                    // Minimised: the page is hidden and asked to give its memory back; it is woken when the window returns.
                    impl_->controller->put_IsVisible(FALSE);
                    if (auto v19 = impl_->view.as<ICoreWebView2_19>()) v19->put_MemoryUsageTargetLevel(COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW);
                    if (auto v3 = impl_->view.as<ICoreWebView2_3>()) {
                        v3->TrySuspend(makeHandler<ICoreWebView2TrySuspendCompletedHandler, HRESULT, BOOL>([this](HRESULT, BOOL) -> HRESULT {
                                           impl_->suspended = true;
                                           return S_OK;
                                       }).get());
                    }
                } else {
                    if (auto v3 = impl_->view.as<ICoreWebView2_3>()) v3->Resume();
                    impl_->suspended = false;
                    if (auto v19 = impl_->view.as<ICoreWebView2_19>()) v19->put_MemoryUsageTargetLevel(COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
                    RECT bounds{};
                    GetClientRect(hwnd_, &bounds);
                    impl_->controller->put_Bounds(bounds);
                    impl_->controller->put_IsVisible(TRUE);
                }
            }
            return 0;
        }
        case WM_POST: {  // (not gated on the page having finished loading: its script announces itself with uiReady, which is before NavigationCompleted)
            std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
            if (impl_->view && text) impl_->view->PostWebMessageAsString(widen(*text).c_str());
            return 0;
        }
        case WM_TIMER: {
            const auto it = timers_.find(static_cast<UINT_PTR>(wParam));
            if (it != timers_.end()) {
                KillTimer(hwnd_, wParam);
                std::function<void()> fn = std::move(it->second);
                timers_.erase(it);
                if (fn) fn();
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

}  // namespace launcher
