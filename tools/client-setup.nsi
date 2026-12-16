; SPDX-FileCopyrightText: 2026 Reese Norris
; SPDX-License-Identifier: MIT

; The Windows installer of the GUI client (tools/client-dist.sh runs makensis):
;   makensis -DVERSION=v2.1.0 -DSRC=dir-with-openfsd-client.exe-and-LICENSE.txt -DOUT=setup.exe
;            [-DADAPTER_VPILOT=dir-with-the-built-adapter] client-setup.nsi
; Per user, no administrator: %LOCALAPPDATA%\Programs\openfsd-client, so the
; client can replace itself and its adapters when it updates (docs/client.md).
; A Start menu entry, an optional desktop shortcut, an entry in Apps &
; features, and the client adapters as components, laid out as the client
; keeps them (src/gui/adapters.h): adapters\ID\VERSION\ and adapters\ID\current.

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include "MUI2.nsh"
!include "Sections.nsh"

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
    CreateShortcut "$SMPROGRAMS\${APP} - Programs and updates.lnk" "$INSTDIR\${EXE}" "--programs"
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

!ifdef ADAPTER_VPILOT
Section /o "vPilot adapter" SecVpilot
    SetOutPath "$INSTDIR\adapters\vpilot\${VERSION}"
    File /r "${ADAPTER_VPILOT}\*.*"
    ; the version in use, as the client writes it (another one before it is
    ; remembered, and its directory removed at the client's next start)
    StrCpy $1 ""
    FileOpen $0 "$INSTDIR\adapters\vpilot\current" r
    IfErrors +3
        FileRead $0 $1
        FileClose $0
    StrCmp $1 "" fresh
    StrCmp $1 "${VERSION}$\n" fresh
        Delete "$INSTDIR\adapters\vpilot\previous"
        Rename "$INSTDIR\adapters\vpilot\current" "$INSTDIR\adapters\vpilot\previous"
  fresh:
    FileOpen $0 "$INSTDIR\adapters\vpilot\current" w
    FileWrite $0 "${VERSION}$\n"
    FileClose $0
    CreateShortcut "$SMPROGRAMS\vPilot (openfsd).lnk" "$INSTDIR\${EXE}" "--launch vpilot"
SectionEnd

Function .onInit
    ; offered ticked where vPilot is installed, or the adapter already was
    StrCpy $1 "$LOCALAPPDATA\Programs\openfsd-client"
    ReadRegStr $2 HKCU "Software\openfsd-client" "InstallDir"
    StrCmp $2 "" +2 0
        StrCpy $1 $2
    IfFileExists "$1\adapters\vpilot\current" tick 0
    IfFileExists "$LOCALAPPDATA\vPilot\vPilot.exe" tick 0
    ; where the adapter's launcher looks too
    ReadRegStr $2 HKCU "Software\vPilot" "Install_Dir"
    StrCmp $2 "" 0 tick
    ReadRegStr $2 HKLM "Software\vPilot" "Install_Dir"
    StrCmp $2 "" done tick
  tick:
    SectionGetFlags ${SecVpilot} $0
    IntOp $0 $0 | ${SF_SELECTED}
    SectionSetFlags ${SecVpilot} $0
  done:
FunctionEnd
!endif

Section "Uninstall"
    Delete "$INSTDIR\${EXE}"
    Delete "$INSTDIR\${EXE}.old"
    Delete "$INSTDIR\${EXE}.new"
    Delete "$INSTDIR\LICENSE.txt"
    Delete "$INSTDIR\uninstall.exe"
    RMDir /r "$INSTDIR\adapters"
    RMDir "$INSTDIR"
    Delete "$SMPROGRAMS\${APP}.lnk"
    Delete "$SMPROGRAMS\${APP} - Programs and updates.lnk"
    Delete "$SMPROGRAMS\vPilot (openfsd).lnk"
    Delete "$DESKTOP\${APP}.lnk"
    DeleteRegKey HKCU "${UNINST_KEY}"
    DeleteRegKey HKCU "Software\openfsd-client"
    ; settings and the device key stay in %APPDATA%\openfsd-client
SectionEnd
