// Loads PaperLitePreview.dll the way Outlook / File Explorer do (COM class
// factory -> IInitializeWithStream -> SetWindow -> DoPreview), waits for it to
// draw, then checks what it shows.
//
//   preview_smoke.exe <PaperLitePreview.dll> <file.pdf> <expected>
//
// <expected> is "loaded" (pages rendered), "password" or "cannot".
// Exit code 0 = as expected.
#include <windows.h>
#include <shobjidl.h>
#include <shlwapi.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

// {3819C614-73D5-4210-AE01-A56175A8BD06}
constexpr CLSID kClsid = {0x3819c614, 0x73d5, 0x4210, {0xae, 0x01, 0xa5, 0x61, 0x75, 0xa8, 0xbd, 0x06}};
using GetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);

std::wstring FullPath(const wchar_t* path) {
    wchar_t buffer[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(path, ARRAYSIZE(buffer), buffer, nullptr);  // also turns / into \.
    return n ? std::wstring(buffer, n) : std::wstring(path);
}

void Pump(DWORD ms) {
    DWORD start = GetTickCount();
    do {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(20);
    } while (GetTickCount() - start < ms);
}

// Draw the preview window into a bitmap and count dark pixels (text and page content).
int CountDarkPixels(HWND window) {
    RECT rc{};
    GetClientRect(window, &rc);
    int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0) return 0;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, dib);
    SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    GdiFlush();
    int dark = 0;
    const auto* px = static_cast<const uint32_t*>(bits);
    for (int i = 0; px && i < w * h; ++i) {
        uint32_t c = px[i];
        int b = c & 0xff, g = (c >> 8) & 0xff, r = (c >> 16) & 0xff;
        if (r < 110 && g < 110 && b < 110) ++dark;
    }
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return dark;
}

std::wstring WindowText(HWND window) {
    wchar_t text[256] = {};
    GetWindowTextW(window, text, ARRAYSIZE(text));
    return text;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        fwprintf(stderr, L"usage: preview_smoke <dll> <pdf> <loaded|password|cannot>\n");
        return 2;
    }
    const std::wstring dll = FullPath(argv[1]);
    const std::wstring pdf = FullPath(argv[2]);
    const std::wstring expected = argv[3];
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int result = 1;
    HMODULE module = LoadLibraryW(dll.c_str());
    if (!module) {
        fwprintf(stderr, L"FAIL: can't load %s (error %lu)\n", dll.c_str(), GetLastError());
        return 1;
    }
    auto getClassObject = reinterpret_cast<GetClassObjectFn>(GetProcAddress(module, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    IPreviewHandler* handler = nullptr;
    IInitializeWithStream* init = nullptr;
    IStream* stream = nullptr;
    HRESULT hr = getClassObject ? getClassObject(kClsid, IID_PPV_ARGS(&factory)) : E_FAIL;
    if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&handler));
    if (SUCCEEDED(hr)) hr = handler->QueryInterface(IID_PPV_ARGS(&init));
    if (SUCCEEDED(hr)) hr = SHCreateStreamOnFileEx(pdf.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream);
    if (SUCCEEDED(hr)) hr = init->Initialize(stream, STGM_READ);
    if (FAILED(hr)) {
        fwprintf(stderr, L"FAIL: setting up the handler failed (0x%08lx)\n", static_cast<unsigned long>(hr));
        return 1;
    }

    // A stand-in for Outlook's reading pane.
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PaperLitePreviewSmokeHost";
    RegisterClassW(&wc);
    HWND host = CreateWindowExW(0, wc.lpszClassName, L"Preview host", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 700, 900,
                                nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    RECT rc{};
    GetClientRect(host, &rc);
    handler->SetWindow(host, &rc);
    hr = handler->DoPreview();
    if (FAILED(hr)) {
        fwprintf(stderr, L"FAIL: DoPreview returned 0x%08lx\n", static_cast<unsigned long>(hr));
        return 1;
    }

    HWND preview = nullptr;
    std::wstring status;
    int dark = 0;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 30000) {
        Pump(200);
        preview = GetWindow(host, GW_CHILD);
        if (!preview) continue;
        status = WindowText(preview);
        if (status.find(L"loading") != std::wstring::npos) continue;
        dark = CountDarkPixels(preview);
        // when loaded, wait until a page has actually been drawn (a page is mostly
        // white with dark text/shapes; the "loading" placeholder is not)
        if (expected != L"loaded" || dark > 3000) break;
    }
    wprintf(L"status: \"%s\", dark pixels: %d\n", status.c_str(), dark);

    bool statusOk = status.find(expected) != std::wstring::npos;
    bool pixelsOk = expected == L"loaded" ? dark > 3000 : dark > 50;  // a message is drawn for errors
    if (statusOk && pixelsOk) {
        // Exercise what Outlook does next: resize, scroll, refocus, then close.
        RECT smaller = rc;
        smaller.bottom = rc.bottom / 2;
        handler->SetRect(&smaller);
        SendMessageW(preview, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA * 10)), 0);
        SendMessageW(preview, WM_KEYDOWN, VK_END, 0);
        handler->SetFocus();
        Pump(1500);
        if (expected == L"loaded" && CountDarkPixels(preview) < 500) {
            fwprintf(stderr, L"FAIL: nothing drawn after scrolling\n");
        } else {
            result = 0;
        }
    } else {
        fwprintf(stderr, L"FAIL: expected \"%s\"\n", expected.c_str());
    }

    handler->Unload();
    init->Release();
    stream->Release();
    handler->Release();
    factory->Release();
    DestroyWindow(host);
    Pump(300);
    // The render thread holds its own reference to the DLL, so this is safe
    // even if it hasn't finished yet.
    FreeLibrary(module);
    CoUninitialize();
    wprintf(result == 0 ? L"PASS\n" : L"FAIL\n");
    return result;
}
