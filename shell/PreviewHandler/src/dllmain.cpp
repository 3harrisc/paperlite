// DLL entry points for the PaperLite PDF preview handler.
//
// The installer writes the registry entries itself. DllRegisterServer /
// DllUnregisterServer do the same for the current user, for developers:
//   regsvr32 PaperLitePreview.dll      (register)
//   regsvr32 /u PaperLitePreview.dll   (unregister)
#include "PdfPreviewHandler.h"

#include <atomic>
#include <new>
#include <string>

HINSTANCE g_hInst = nullptr;

namespace {

std::atomic<long> g_refs{0};

// IID of IPreviewHandler, the "shellex" key that maps a file type to its previewer
constexpr wchar_t kPreviewHandlerShellEx[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
// prevhost.exe surrogate that hosts preview handlers out of process
#ifdef _WIN64
constexpr wchar_t kPrevhostAppId[] = L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}";
#else
constexpr wchar_t kPrevhostAppId[] = L"{534A1E02-D58F-44f0-B58B-36CBED287C7C}";
#endif
constexpr wchar_t kName[] = L"PaperLite PDF Preview";

class ClassFactory final : public IClassFactory {
public:
    ClassFactory() { DllAddRef(); }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_ref);
        if (ref == 0) delete this;
        return ref;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        return PdfPreviewHandler_CreateInstance(riid, ppv);
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) DllAddRef();
        else DllRelease();
        return S_OK;
    }

private:
    ~ClassFactory() { DllRelease(); }
    LONG m_ref = 1;
};

HRESULT SetValue(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    LSTATUS status = RegSetKeyValueW(root, key.c_str(), name, REG_SZ, value.c_str(),
                                     static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    return HRESULT_FROM_WIN32(status);
}

}  // namespace

void DllAddRef() { ++g_refs; }
void DllRelease() { --g_refs; }

BOOL APIENTRY DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (clsid != CLSID_PaperLitePdfPreview) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) ClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow() {
    if (g_refs != 0) return S_FALSE;
    // No previews are open, so no windows of our class exist. Unregister it now:
    // if the DLL is loaded again later, the class must point at the new copy.
    PdfPreview_UnregisterWindowClass();
    return S_OK;
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(g_hInst, path, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());

    const std::wstring clsidKey = std::wstring(L"Software\\Classes\\CLSID\\") + kClsidString;
    HRESULT hr = SetValue(HKEY_CURRENT_USER, clsidKey, nullptr, kName);
    if (SUCCEEDED(hr)) hr = SetValue(HKEY_CURRENT_USER, clsidKey, L"DisplayName", kName);
    if (SUCCEEDED(hr)) hr = SetValue(HKEY_CURRENT_USER, clsidKey, L"AppID", kPrevhostAppId);
    if (SUCCEEDED(hr)) hr = SetValue(HKEY_CURRENT_USER, clsidKey + L"\\InprocServer32", nullptr, path);
    if (SUCCEEDED(hr)) hr = SetValue(HKEY_CURRENT_USER, clsidKey + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    for (const wchar_t* type : {L"Software\\Classes\\.pdf", L"Software\\Classes\\SystemFileAssociations\\.pdf"}) {
        if (SUCCEEDED(hr))
            hr = SetValue(HKEY_CURRENT_USER, std::wstring(type) + L"\\shellex\\" + kPreviewHandlerShellEx, nullptr, kClsidString);
    }
    if (SUCCEEDED(hr))
        hr = SetValue(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", kClsidString, kName);
    return hr;
}

STDAPI DllUnregisterServer() {
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\CLSID\\") + kClsidString).c_str());
    for (const wchar_t* type : {L"Software\\Classes\\.pdf", L"Software\\Classes\\SystemFileAssociations\\.pdf"}) {
        std::wstring key = std::wstring(type) + L"\\shellex\\" + kPreviewHandlerShellEx;
        wchar_t current[64] = {};
        DWORD size = sizeof(current);
        // only remove the mapping if it still points at us
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, current, &size) == ERROR_SUCCESS &&
            _wcsicmp(current, kClsidString) == 0)
            RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    }
    HKEY handlers = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", 0,
                      KEY_SET_VALUE, &handlers) == ERROR_SUCCESS) {
        RegDeleteValueW(handlers, kClsidString);
        RegCloseKey(handlers);
    }
    return S_OK;
}
