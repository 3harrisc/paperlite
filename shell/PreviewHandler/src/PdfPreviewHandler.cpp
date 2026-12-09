#include "PdfPreviewHandler.h"

#include <shlwapi.h>
#include <windowsx.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr wchar_t kWindowClass[] = L"PaperLitePdfPreviewWindow";
constexpr UINT WM_APP_UPDATE = WM_APP + 1;
constexpr int kMargin = 12;          // space around the pages (px)
constexpr int kGap = 10;             // space between pages (px)
constexpr int kLineStep = 48;        // scroll step for arrow keys (px)
constexpr size_t kCacheSize = 24;    // rendered pages kept in memory
constexpr size_t kMaxWanted = 8;     // pages requested at once (must stay well under kCacheSize)
constexpr int kMaxRenderWidth = 1600;
constexpr size_t kMaxFileBytes = size_t(1) << 30;  // don't try to preview files over 1 GB

std::atomic<bool> g_classRegistered{false};

// ------------------------------------------------------------------ shared state

struct PageBitmap {
    std::vector<uint8_t> bytes;  // a complete .bmp file
    const BITMAPINFO* info = nullptr;
    const void* bits = nullptr;
    int width = 0;
    int height = 0;
};

// State shared between the preview window (UI thread) and the render thread.
struct Shared {
    std::mutex m;
    std::condition_variable cv;
    std::vector<uint8_t> data;   // the PDF file
    HWND hwnd = nullptr;         // where to post updates; null once the window is gone
    bool cancel = false;
    bool loaded = false;
    HRESULT error = S_OK;
    bool passwordProtected = false;  // load failed and the file has an /Encrypt entry
    std::vector<std::pair<float, float>> sizes;  // page width/height
    std::map<int, std::shared_ptr<PageBitmap>> cache;
    std::list<int> lru;  // most recently rendered first
    std::set<int> failed;
    std::vector<std::pair<int, int>> wanted;  // (page, width) the window would like rendered

    void NotifyLocked() {
        if (hwnd) PostMessageW(hwnd, WM_APP_UPDATE, 0, 0);
    }
};

bool HasEncryptEntry(const std::vector<uint8_t>& data) {
    static const char needle[] = "/Encrypt";
    return std::search(data.begin(), data.end(), needle, needle + sizeof(needle) - 1) != data.end();
}

std::shared_ptr<PageBitmap> ParseBmp(std::vector<uint8_t>&& bytes) {
    if (bytes.size() < sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) || bytes[0] != 'B' || bytes[1] != 'M')
        return nullptr;
    auto bmp = std::make_shared<PageBitmap>();
    bmp->bytes = std::move(bytes);
    const auto* fh = reinterpret_cast<const BITMAPFILEHEADER*>(bmp->bytes.data());
    if (fh->bfOffBits >= bmp->bytes.size()) return nullptr;
    bmp->info = reinterpret_cast<const BITMAPINFO*>(bmp->bytes.data() + sizeof(BITMAPFILEHEADER));
    bmp->bits = bmp->bytes.data() + fh->bfOffBits;
    bmp->width = bmp->info->bmiHeader.biWidth;
    bmp->height = std::abs(bmp->info->bmiHeader.biHeight);
    if (bmp->width <= 0 || bmp->height <= 0) return nullptr;
    return bmp;
}

// ------------------------------------------------------------------ render thread

void RenderLoop(const std::shared_ptr<Shared>& s) {
    using namespace winrt;
    using namespace winrt::Windows::Storage::Streams;
    using namespace winrt::Windows::Data::Pdf;

    InMemoryRandomAccessStream mem;  // must outlive the document
    PdfDocument doc{nullptr};
    try {
        {
            DataWriter writer(mem);
            writer.WriteBytes(array_view<uint8_t const>(s->data.data(), s->data.data() + s->data.size()));
            writer.StoreAsync().get();
            writer.FlushAsync().get();
            writer.DetachStream();
        }
        mem.Seek(0);
        doc = PdfDocument::LoadFromStreamAsync(mem).get();
        std::vector<std::pair<float, float>> sizes;
        for (uint32_t i = 0; i < doc.PageCount(); ++i) {
            auto size = doc.GetPage(i).Size();
            sizes.emplace_back(std::max(1.0f, size.Width), std::max(1.0f, size.Height));
        }
        std::lock_guard lock(s->m);
        s->sizes = std::move(sizes);
        s->loaded = true;
        s->data.clear();
        s->data.shrink_to_fit();
        s->NotifyLocked();
    } catch (hresult_error const& e) {
        std::lock_guard lock(s->m);
        s->error = FAILED(e.code()) ? static_cast<HRESULT>(e.code()) : E_FAIL;
        s->passwordProtected = HasEncryptEntry(s->data);
        s->NotifyLocked();
        return;
    } catch (...) {
        std::lock_guard lock(s->m);
        s->error = E_FAIL;
        s->passwordProtected = HasEncryptEntry(s->data);
        s->NotifyLocked();
        return;
    }

    for (;;) {
        int page = 0, width = 0;
        {
            std::unique_lock lock(s->m);
            s->cv.wait(lock, [&] { return s->cancel || !s->wanted.empty(); });
            if (s->cancel) return;
            page = s->wanted.front().first;
            width = s->wanted.front().second;
            s->wanted.erase(s->wanted.begin());
            auto it = s->cache.find(page);
            if (s->failed.count(page) || (it != s->cache.end() && std::abs(it->second->width - width) <= width / 4))
                continue;
        }

        std::shared_ptr<PageBitmap> bmp;
        try {
            auto pdfPage = doc.GetPage(static_cast<uint32_t>(page));
            auto size = pdfPage.Size();
            PdfPageRenderOptions options;
            options.DestinationWidth(static_cast<uint32_t>(width));
            options.DestinationHeight(static_cast<uint32_t>(std::max(1.0f, size.Height * width / std::max(1.0f, size.Width))));
            options.BitmapEncoderId(winrt::Windows::Graphics::Imaging::BitmapEncoder::BmpEncoderId());
            InMemoryRandomAccessStream out;
            pdfPage.RenderToStreamAsync(out, options).get();
            auto byteCount = static_cast<uint32_t>(out.Size());
            out.Seek(0);
            DataReader reader(out);
            reader.LoadAsync(byteCount).get();
            std::vector<uint8_t> bytes(byteCount);
            reader.ReadBytes(bytes);
            bmp = ParseBmp(std::move(bytes));
        } catch (...) {
            bmp = nullptr;
        }

        std::lock_guard lock(s->m);
        if (s->cancel) return;
        if (bmp) {
            s->cache[page] = bmp;
            s->lru.remove(page);
            s->lru.push_front(page);
            while (s->lru.size() > kCacheSize) {
                s->cache.erase(s->lru.back());
                s->lru.pop_back();
            }
        } else {
            s->failed.insert(page);
        }
        s->NotifyLocked();
    }
}

struct ThreadArg {
    std::shared_ptr<Shared> shared;
    HMODULE module;  // keeps this DLL loaded until the thread has finished
};

DWORD WINAPI RenderThreadProc(LPVOID param) {
    auto* arg = static_cast<ThreadArg*>(param);
    HMODULE module = arg->module;
    {
        std::shared_ptr<Shared> shared = std::move(arg->shared);
        delete arg;
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            RenderLoop(shared);
            winrt::uninit_apartment();
        } catch (...) {
            std::lock_guard lock(shared->m);
            shared->error = E_FAIL;
            shared->NotifyLocked();
        }
    }
    FreeLibraryAndExitThread(module, 0);
}

// ------------------------------------------------------------------ preview window

struct PreviewView {
    std::shared_ptr<Shared> s;
    COLORREF background = RGB(232, 233, 237);
    COLORREF text = RGB(60, 64, 72);
    int scroll = 0;
    int contentHeight = 0;
    std::wstring status;
};

bool IsPasswordError(HRESULT error, bool passwordProtected) {
    return passwordProtected || error == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD);
}

int PageHeight(int availableWidth, const std::pair<float, float>& size) {
    return std::max(1, static_cast<int>(availableWidth * size.second / size.first));
}

int AvailableWidth(int clientWidth) {
    return std::max(40, clientWidth - 2 * kMargin);
}

void UpdateStatus(PreviewView* v, HWND hwnd) {
    std::wstring status;
    {
        std::lock_guard lock(v->s->m);
        if (FAILED(v->s->error)) {
            wchar_t code[16];
            swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(v->s->error));
            status = (IsPasswordError(v->s->error, v->s->passwordProtected) ? L"password protected (" : L"cannot preview (") +
                     std::wstring(code) + L")";
        }
        else if (v->s->loaded)
            status = L"loaded " + std::to_wstring(v->s->sizes.size()) + L" pages";
        else
            status = L"loading";
    }
    if (status != v->status) {
        v->status = status;
        // the window title is never shown (it's a child window); it lets tests and
        // accessibility tools see what the preview is doing
        SetWindowTextW(hwnd, (L"PaperLite PDF preview: " + status).c_str());
    }
}

void Layout(PreviewView* v, HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    std::vector<std::pair<float, float>> sizes;
    {
        std::lock_guard lock(v->s->m);
        sizes = v->s->sizes;
    }
    int available = AvailableWidth(rc.right);
    int y = kMargin;
    for (const auto& size : sizes) y += PageHeight(available, size) + kGap;
    v->contentHeight = sizes.empty() ? 0 : y - kGap + kMargin;
    int maxScroll = std::max(0, v->contentHeight - static_cast<int>(rc.bottom));
    v->scroll = std::clamp(v->scroll, 0, maxScroll);

    SCROLLINFO si{sizeof(si)};
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = std::max(0, v->contentHeight - 1);
    si.nPage = static_cast<UINT>(std::max(0L, rc.bottom));
    si.nPos = v->scroll;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
}

void ScrollTo(PreviewView* v, HWND hwnd, int position) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int maxScroll = std::max(0, v->contentHeight - static_cast<int>(rc.bottom));
    position = std::clamp(position, 0, maxScroll);
    if (position == v->scroll) return;
    v->scroll = position;
    SCROLLINFO si{sizeof(si)};
    si.fMask = SIF_POS;
    si.nPos = position;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void DrawMessage(HDC dc, const RECT& rc, const wchar_t* message, COLORREF color) {
    HFONT font = CreateFontW(-MulDiv(10, GetDeviceCaps(dc, LOGPIXELSY), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    RECT box = rc;
    box.left += 24;
    box.right -= 24;
    RECT measure = box;
    DrawTextW(dc, message, -1, &measure, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    int height = measure.bottom - measure.top;
    box.top = rc.top + std::max(0, static_cast<int>((rc.bottom - rc.top - height) / 2));
    box.bottom = box.top + height;
    DrawTextW(dc, message, -1, &box, DT_CENTER | DT_WORDBREAK);
    SelectObject(dc, oldFont);
    DeleteObject(font);
}

void Paint(PreviewView* v, HWND hwnd, HDC target) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;

    HDC dc = CreateCompatibleDC(target);
    HBITMAP canvas = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ oldBitmap = SelectObject(dc, canvas);
    HBRUSH background = CreateSolidBrush(v->background);
    FillRect(dc, &rc, background);
    DeleteObject(background);

    bool loaded = false;
    bool passwordProtected = false;
    HRESULT error = S_OK;
    std::vector<std::pair<float, float>> sizes;
    {
        std::lock_guard lock(v->s->m);
        loaded = v->s->loaded;
        error = v->s->error;
        passwordProtected = v->s->passwordProtected;
        sizes = v->s->sizes;
    }

    if (FAILED(error)) {
        DrawMessage(dc, rc,
                    IsPasswordError(error, passwordProtected)
                        ? L"This PDF is password protected, so it can't be previewed.\nDouble-click the attachment to open it."
                        : L"This PDF can't be previewed.\nDouble-click the attachment to open it.",
                    v->text);
    } else if (!loaded) {
        DrawMessage(dc, rc, L"Loading preview…", v->text);
    } else if (sizes.empty()) {
        DrawMessage(dc, rc, L"This PDF has no pages.", v->text);
    } else {
        int available = AvailableWidth(rc.right);
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi == 0) dpi = 96;
        int renderWidth = std::min(kMaxRenderWidth, ((MulDiv(available, static_cast<int>(dpi), 96) + 99) / 100) * 100);

        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
        HBRUSH border = CreateSolidBrush(RGB(200, 202, 208));

        std::vector<std::pair<int, int>> wanted;
        int y = kMargin - v->scroll;
        for (int i = 0; i < static_cast<int>(sizes.size()); ++i) {
            int h = PageHeight(available, sizes[i]);
            RECT page{kMargin, y, kMargin + available, y + h};
            // pages a little above/below the view are prepared too, so scrolling stays smooth
            bool nearView = page.bottom >= -rc.bottom / 2 && page.top <= rc.bottom + rc.bottom / 2;
            if (nearView) {
                std::shared_ptr<PageBitmap> bmp;
                bool failed = false;
                {
                    std::lock_guard lock(v->s->m);
                    auto it = v->s->cache.find(i);
                    if (it != v->s->cache.end()) bmp = it->second;
                    failed = v->s->failed.count(i) != 0;
                }
                bool visible = page.bottom >= 0 && page.top <= rc.bottom;
                if (visible) {
                    if (bmp) {
                        StretchDIBits(dc, page.left, page.top, page.right - page.left, page.bottom - page.top, 0, 0,
                                      bmp->width, bmp->height, bmp->bits, bmp->info, DIB_RGB_COLORS, SRCCOPY);
                    } else {
                        FillRect(dc, &page, white);
                        if (failed) DrawMessage(dc, page, L"This page can't be previewed.", v->text);
                    }
                    FrameRect(dc, &page, border);
                }
                bool needsRender = !bmp || std::abs(bmp->width - renderWidth) > renderWidth / 4;
                if (needsRender && !failed) {
                    // visible pages first, then the ones just outside the view
                    if (visible) wanted.insert(wanted.begin(), {i, renderWidth});
                    else wanted.emplace_back(i, renderWidth);
                }
            }
            y += h + kGap;
        }
        DeleteObject(white);
        DeleteObject(border);

        if (wanted.size() > kMaxWanted) wanted.resize(kMaxWanted);
        {
            std::lock_guard lock(v->s->m);
            v->s->wanted = std::move(wanted);
        }
        v->s->cv.notify_one();
    }

    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(canvas);
    DeleteDC(dc);
}

LRESULT CALLBACK PreviewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* v = reinterpret_cast<PreviewView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        break;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (v) Paint(v, hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (v) Paint(v, hwnd, reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_SIZE:
    case WM_APP_UPDATE:
        if (v) {
            UpdateStatus(v, hwnd);
            Layout(v, hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_VSCROLL:
        if (v) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            SCROLLINFO si{sizeof(si)};
            si.fMask = SIF_ALL;
            GetScrollInfo(hwnd, SB_VERT, &si);
            int pos = v->scroll;
            switch (LOWORD(wParam)) {
            case SB_LINEUP: pos -= kLineStep; break;
            case SB_LINEDOWN: pos += kLineStep; break;
            case SB_PAGEUP: pos -= rc.bottom; break;
            case SB_PAGEDOWN: pos += rc.bottom; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION: pos = si.nTrackPos; break;
            case SB_TOP: pos = 0; break;
            case SB_BOTTOM: pos = v->contentHeight; break;
            default: break;
            }
            ScrollTo(v, hwnd, pos);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (v) ScrollTo(v, hwnd, v->scroll - GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;
    case WM_KEYDOWN:
        if (v) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            switch (wParam) {
            case VK_UP: ScrollTo(v, hwnd, v->scroll - kLineStep); return 0;
            case VK_DOWN: ScrollTo(v, hwnd, v->scroll + kLineStep); return 0;
            case VK_PRIOR: ScrollTo(v, hwnd, v->scroll - rc.bottom); return 0;
            case VK_NEXT:
            case VK_SPACE: ScrollTo(v, hwnd, v->scroll + rc.bottom); return 0;
            case VK_HOME: ScrollTo(v, hwnd, 0); return 0;
            case VK_END: ScrollTo(v, hwnd, v->contentHeight); return 0;
            default: break;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool EnsureWindowClass() {
    if (g_classRegistered) return true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = PreviewWndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_classRegistered = true;
    return true;
}

// ------------------------------------------------------------------ COM object

class PdfPreviewHandler final : public IPreviewHandler,
                                public IInitializeWithStream,
                                public IObjectWithSite,
                                public IOleWindow,
                                public IPreviewHandlerVisuals {
public:
    PdfPreviewHandler() { DllAddRef(); }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        static const QITAB qit[] = {
            QITABENT(PdfPreviewHandler, IPreviewHandler),
            QITABENT(PdfPreviewHandler, IInitializeWithStream),
            QITABENT(PdfPreviewHandler, IObjectWithSite),
            QITABENT(PdfPreviewHandler, IOleWindow),
            QITABENT(PdfPreviewHandler, IPreviewHandlerVisuals),
            {nullptr, 0},
        };
        return QISearch(this, qit, riid, ppv);
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_ref);
        if (ref == 0) delete this;
        return ref;
    }

    // IInitializeWithStream: Outlook and Explorer hand us the file as a stream
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override {
        if (!stream) return E_INVALIDARG;
        if (m_stream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        m_stream = stream;
        m_stream->AddRef();
        return S_OK;
    }

    // IObjectWithSite
    IFACEMETHODIMP SetSite(IUnknown* site) override {
        if (m_frame) { m_frame->Release(); m_frame = nullptr; }
        if (m_site) { m_site->Release(); m_site = nullptr; }
        m_site = site;
        if (m_site) {
            m_site->AddRef();
            m_site->QueryInterface(IID_PPV_ARGS(&m_frame));
        }
        return S_OK;
    }
    IFACEMETHODIMP GetSite(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        return m_site ? m_site->QueryInterface(riid, ppv) : E_FAIL;
    }

    // IOleWindow
    IFACEMETHODIMP GetWindow(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = m_parent;
        return S_OK;
    }
    IFACEMETHODIMP ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    // IPreviewHandler
    IFACEMETHODIMP SetWindow(HWND hwnd, const RECT* rc) override {
        if (!hwnd || !rc) return E_INVALIDARG;
        m_parent = hwnd;
        m_rect = *rc;
        if (m_hwnd) {
            ::SetParent(m_hwnd, m_parent);
            ::SetWindowPos(m_hwnd, nullptr, m_rect.left, m_rect.top, m_rect.right - m_rect.left,
                           m_rect.bottom - m_rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return S_OK;
    }
    IFACEMETHODIMP SetRect(const RECT* rc) override {
        if (!rc) return E_INVALIDARG;
        m_rect = *rc;
        if (m_hwnd)
            ::SetWindowPos(m_hwnd, nullptr, m_rect.left, m_rect.top, m_rect.right - m_rect.left,
                           m_rect.bottom - m_rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return S_OK;
    }
    IFACEMETHODIMP DoPreview() override {
        if (m_hwnd) return S_OK;
        if (!m_stream || !m_parent) return E_FAIL;
        if (!EnsureWindowClass()) return HRESULT_FROM_WIN32(GetLastError());

        auto shared = std::make_shared<Shared>();
        shared->data = ReadStream(m_stream);
        if (shared->data.empty()) shared->error = E_FAIL;

        m_view = std::make_unique<PreviewView>();
        m_view->s = shared;
        m_view->background = m_background;
        m_view->text = m_text;
        m_hwnd = CreateWindowExW(0, kWindowClass, L"PaperLite PDF preview", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPSIBLINGS,
                                 m_rect.left, m_rect.top, m_rect.right - m_rect.left, m_rect.bottom - m_rect.top,
                                 m_parent, nullptr, g_hInst, m_view.get());
        if (!m_hwnd) {
            HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
            m_view.reset();
            return FAILED(hr) ? hr : E_FAIL;
        }
        {
            std::lock_guard lock(shared->m);
            shared->hwnd = m_hwnd;
        }
        if (SUCCEEDED(shared->error)) StartRenderThread(shared);
        PostMessageW(m_hwnd, WM_APP_UPDATE, 0, 0);
        return S_OK;
    }
    IFACEMETHODIMP Unload() override {
        if (m_view) {
            {
                std::lock_guard lock(m_view->s->m);
                m_view->s->cancel = true;
                m_view->s->hwnd = nullptr;
            }
            m_view->s->cv.notify_all();
        }
        if (m_hwnd) {
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        m_view.reset();
        if (m_stream) {
            m_stream->Release();
            m_stream = nullptr;
        }
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (m_hwnd) ::SetFocus(m_hwnd);
        return S_OK;
    }
    IFACEMETHODIMP QueryFocus(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = ::GetFocus();
        return *phwnd ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    IFACEMETHODIMP TranslateAccelerator(MSG* msg) override {
        return m_frame ? m_frame->TranslateAccelerator(msg) : S_FALSE;
    }

    // IPreviewHandlerVisuals: use the host's colours so the preview fits in
    IFACEMETHODIMP SetBackgroundColor(COLORREF color) override {
        m_background = color;
        if (m_view) m_view->background = color;
        if (m_hwnd) InvalidateRect(m_hwnd, nullptr, FALSE);
        return S_OK;
    }
    IFACEMETHODIMP SetFont(const LOGFONTW*) override { return S_OK; }
    IFACEMETHODIMP SetTextColor(COLORREF color) override {
        m_text = color;
        if (m_view) m_view->text = color;
        if (m_hwnd) InvalidateRect(m_hwnd, nullptr, FALSE);
        return S_OK;
    }

private:
    ~PdfPreviewHandler() {
        Unload();
        SetSite(nullptr);
        DllRelease();
    }

    static std::vector<uint8_t> ReadStream(IStream* stream) {
        std::vector<uint8_t> data;
        STATSTG stat{};
        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart > 0 &&
            stat.cbSize.QuadPart < kMaxFileBytes)
            data.reserve(static_cast<size_t>(stat.cbSize.QuadPart));
        LARGE_INTEGER zero{};
        stream->Seek(zero, STREAM_SEEK_SET, nullptr);
        std::vector<uint8_t> buffer(256 * 1024);
        for (;;) {
            ULONG read = 0;
            HRESULT hr = stream->Read(buffer.data(), static_cast<ULONG>(buffer.size()), &read);
            if (FAILED(hr) || read == 0) break;
            data.insert(data.end(), buffer.begin(), buffer.begin() + read);
            if (data.size() > kMaxFileBytes) return {};
        }
        return data;
    }

    static void StartRenderThread(const std::shared_ptr<Shared>& shared) {
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&RenderThreadProc), &module);
        auto* arg = new ThreadArg{shared, module};
        HANDLE thread = CreateThread(nullptr, 0, RenderThreadProc, arg, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
            return;
        }
        delete arg;
        if (module) FreeLibrary(module);
        std::lock_guard lock(shared->m);
        shared->error = E_FAIL;
    }

    LONG m_ref = 1;
    HWND m_parent = nullptr;
    HWND m_hwnd = nullptr;
    RECT m_rect{};
    IStream* m_stream = nullptr;
    IUnknown* m_site = nullptr;
    IPreviewHandlerFrame* m_frame = nullptr;
    COLORREF m_background = RGB(232, 233, 237);
    COLORREF m_text = RGB(60, 64, 72);
    std::unique_ptr<PreviewView> m_view;
};

}  // namespace

HRESULT PdfPreviewHandler_CreateInstance(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    auto* handler = new (std::nothrow) PdfPreviewHandler();
    if (!handler) return E_OUTOFMEMORY;
    HRESULT hr = handler->QueryInterface(riid, ppv);
    handler->Release();
    return hr;
}

void PdfPreview_UnregisterWindowClass() {
    if (g_classRegistered.exchange(false)) UnregisterClassW(kWindowClass, g_hInst);
}
