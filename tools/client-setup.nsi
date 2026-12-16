; SPDX-FileCopyrightText: 2026 Reese Norris
; SPDX-License-Identifier: MIT

; The Windows installer of the GUI client (tools/client-dist.sh runs makensis):
;   makensis -DVERSION=v2.1.0 -DSRC=dir-with-openfsd-client.exe-and-LICENSE.txt -DOUT=setup.exe client-setup.nsi
; Per user, no administrator: %LOCALAPPDATA%\Programs\openfsd-client, so the
; client can replace itself when it updates (docs/client.md). A Start menu
; entry, an optional desktop shortcut and an entry in Apps & features.

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include "MUI2.nsh"

!define APP "openfsd client"
!define EXE "openfsd-client.exe"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\openfsd-client"

Name "${APP}"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\openfsd-client"
InstallDirRegKey HKCU "Software\openfsd-client" "InstallDir"
BrandingText "openfsd ${VERSION}"

!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP}"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${SRC}\LICENSE.txt"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Section "${APP}" SecMain
    SectionIn RO
    SetOutPath "$INSTDIR"
    ; a running client holds its exe: move it aside (it goes at the next start)
    Delete "$INSTDIR\${EXE}.old"
    IfFileExists "$INSTDIR\${EXE}" 0 +2
        Rename "$INSTDIR\${EXE}" "$INSTDIR\${EXE}.old"
    File "${SRC}\${EXE}"
    File "${SRC}\LICENSE.txt"
    WriteUninstaller "$INSTDIR\uninstall.exe"
    CreateShortcut "$SMPROGRAMS\${APP}.lnk" "$INSTDIR\${EXE}"
    WriteRegStr HKCU "Software\openfsd-client" "InstallDir" "$INSTDIR"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP}"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "openfsd"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${EXE}"
    WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
SectionEnd

Section "Desktop shortcut" SecDesktop
    CreateShortcut "$DESKTOP\${APP}.lnk" "$INSTDIR\${EXE}"
SectionEnd

Section "Uninstall"
    Delete "$INSTDIR\${EXE}"
    Delete "$INSTDIR\${EXE}.old"
    Delete "$INSTDIR\${EXE}.new"
    Delete "$INSTDIR\LICENSE.txt"
    Delete "$INSTDIR\uninstall.exe"
    RMDir "$INSTDIR"
    Delete "$SMPROGRAMS\${APP}.lnk"
    Delete "$DESKTOP\${APP}.lnk"
    DeleteRegKey HKCU "${UNINST_KEY}"
    DeleteRegKey HKCU "Software\openfsd-client"
    ; settings and the device key stay in %APPDATA%\openfsd-client
SectionEnd
