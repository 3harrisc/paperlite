; Inno Setup script for PaperLite PDF.
; Build:  iscc /DAppVersion=0.1.0 installer\paperlite.iss
; Needs dist\PaperLite\ from "pyinstaller paperlite.spec" first.

#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#define AppName "PaperLite PDF"
#define AppExe "PaperLite.exe"

[Setup]
AppId={{6E0F3C59-2B7D-4D7B-9A55-2F1C2C9E7A11}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=PaperLite
DefaultDirName={autopf}\PaperLite PDF
DefaultGroupName={#AppName}
UninstallDisplayIcon={app}\{#AppExe}
OutputDir=Output
OutputBaseFilename=PaperLite-PDF-Setup-{#AppVersion}
SetupIconFile=..\assets\icon.ico
LicenseFile=..\LICENSE
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Install for the current user without needing admin rights; can still pick all users.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ChangesAssociations=yes
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Shortcuts:"
Name: "contextmenu"; Description: "Add ""Compress with PaperLite"" to the right-click menu for PDFs"; GroupDescription: "Explorer:"
Name: "previewpdf"; Description: "Preview PDF attachments in Outlook and PDFs in File Explorer's preview pane"; GroupDescription: "Explorer:"
Name: "openwith"; Description: "Add PaperLite to ""Open with"" for PDF files"; GroupDescription: "Explorer:"

[Files]
Source: "..\dist\PaperLite\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
#define PreviewX64 AddBackslash(SourcePath) + "..\build\preview-x64\Release\PaperLitePreview.dll"
#define PreviewX86 AddBackslash(SourcePath) + "..\build\preview-Win32\Release\PaperLitePreview.dll"
#define HasPreview FileExists(PreviewX64) && FileExists(PreviewX86)
#if HasPreview
; PDF previewer for Outlook / File Explorer. Each version goes in its own folder:
; Outlook keeps the previewer loaded, so an update must not need to overwrite it.
Source: "{#PreviewX64}"; DestDir: "{app}\preview\{#AppVersion}\x64"; Flags: ignoreversion; Check: IsWin64
Source: "{#PreviewX86}"; DestDir: "{app}\preview\{#AppVersion}\x86"; Flags: ignoreversion
#endif

[InstallDelete]
; old previewer versions (any still in use are skipped and cleaned up next time)
Type: filesandordirs; Name: "{app}\preview"

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
; Right-click > Compress with PaperLite
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.pdf\shell\PaperLiteCompress"; ValueType: string; ValueName: ""; ValueData: "Compress with PaperLite"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.pdf\shell\PaperLiteCompress"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#AppExe}"",0"; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.pdf\shell\PaperLiteCompress\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"" --compress-dialog ""%1"""; Tasks: contextmenu
; Open with
Root: HKA; Subkey: "Software\Classes\PaperLite.PDF"; ValueType: string; ValueName: ""; ValueData: "PDF Document"; Flags: uninsdeletekey; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\PaperLite.PDF\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"",0"; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\PaperLite.PDF\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"" ""%1"""; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\.pdf\OpenWithProgids"; ValueType: string; ValueName: "PaperLite.PDF"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\Applications\{#AppExe}\SupportedTypes"; ValueType: string; ValueName: ".pdf"; ValueData: ""; Flags: uninsdeletekey; Tasks: openwith

#if HasPreview
; PDF previewer: register the 64-bit and 32-bit builds (32-bit Office looks in the 32-bit registry view)
Root: HKA64; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: ""; ValueData: "PaperLite PDF Preview"; Flags: uninsdeletekey; Tasks: previewpdf; Check: IsWin64
Root: HKA64; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: "DisplayName"; ValueData: "PaperLite PDF Preview"; Tasks: previewpdf; Check: IsWin64
Root: HKA64; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: "AppID"; ValueData: "{{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}"; Tasks: previewpdf; Check: IsWin64
Root: HKA64; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}\InprocServer32"; ValueType: string; ValueName: ""; ValueData: "{app}\preview\{#AppVersion}\x64\PaperLitePreview.dll"; Tasks: previewpdf; Check: IsWin64
Root: HKA64; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"; Tasks: previewpdf; Check: IsWin64
Root: HKA32; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: ""; ValueData: "PaperLite PDF Preview"; Flags: uninsdeletekey; Tasks: previewpdf
Root: HKA32; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: "DisplayName"; ValueData: "PaperLite PDF Preview"; Tasks: previewpdf
Root: HKA32; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueType: string; ValueName: "AppID"; ValueData: "{{534A1E02-D58F-44f0-B58B-36CBED287C7C}"; Tasks: previewpdf
Root: HKA32; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}\InprocServer32"; ValueType: string; ValueName: ""; ValueData: "{app}\preview\{#AppVersion}\x86\PaperLitePreview.dll"; Tasks: previewpdf
Root: HKA32; Subkey: "Software\Classes\CLSID\{{3819C614-73D5-4210-AE01-A56175A8BD06}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"; Tasks: previewpdf
Root: HKA; Subkey: "Software\Classes\.pdf\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueName: ""; ValueData: "{{3819C614-73D5-4210-AE01-A56175A8BD06}"; Flags: uninsdeletekey; Tasks: previewpdf
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.pdf\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueName: ""; ValueData: "{{3819C614-73D5-4210-AE01-A56175A8BD06}"; Flags: uninsdeletekey; Tasks: previewpdf
Root: HKA; Subkey: "Software\Classes\PaperLite.PDF\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueName: ""; ValueData: "{{3819C614-73D5-4210-AE01-A56175A8BD06}"; Flags: uninsdeletekey; Tasks: previewpdf
Root: HKA64; Subkey: "Software\Microsoft\Windows\CurrentVersion\PreviewHandlers"; ValueType: string; ValueName: "{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueData: "PaperLite PDF Preview"; Flags: uninsdeletevalue; Tasks: previewpdf; Check: IsWin64
Root: HKA32; Subkey: "Software\Microsoft\Windows\CurrentVersion\PreviewHandlers"; ValueType: string; ValueName: "{{3819C614-73D5-4210-AE01-A56175A8BD06}"; ValueData: "PaperLite PDF Preview"; Flags: uninsdeletevalue; Tasks: previewpdf
#endif

[Run]
Filename: "{app}\{#AppExe}"; Description: "Launch {#AppName}"; Flags: nowait postinstall skipifsilent
; after a silent update, reopen the app automatically
Filename: "{app}\{#AppExe}"; Flags: nowait runasoriginaluser; Check: WizardSilent
