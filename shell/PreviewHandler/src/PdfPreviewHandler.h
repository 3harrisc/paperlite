// PaperLite PDF preview handler.
//
// A Windows "preview handler" (IPreviewHandler) shows a file's contents inside
// another program's window. Classic Outlook uses these for attachment previews
// and File Explorer uses them for its preview pane. Without one registered for
// .pdf, Outlook says "This file cannot be previewed because there is no
// previewer installed for it".
//
// Pages are rendered with Windows.Data.Pdf, the PDF engine built into
// Windows 10/11, so the DLL has no third-party dependencies.
#pragma once

#include <windows.h>
#include <unknwn.h>
#include <shobjidl.h>
#include <ocidl.h>

extern HINSTANCE g_hInst;
void DllAddRef();
void DllRelease();

// {3819C614-73D5-4210-AE01-A56175A8BD06}
inline constexpr CLSID CLSID_PaperLitePdfPreview = {
    0x3819c614, 0x73d5, 0x4210, {0xae, 0x01, 0xa5, 0x61, 0x75, 0xa8, 0xbd, 0x06}};
inline constexpr wchar_t kClsidString[] = L"{3819C614-73D5-4210-AE01-A56175A8BD06}";

HRESULT PdfPreviewHandler_CreateInstance(REFIID riid, void** ppv);

// Unregisters the preview window class (called when the DLL is about to unload).
void PdfPreview_UnregisterWindowClass();
