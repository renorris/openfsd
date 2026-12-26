; SPDX-FileCopyrightText: 2026 Reese Norris
; SPDX-License-Identifier: MIT

; The Windows installer of the GUI client (tools/client-dist.sh runs makensis):
;   makensis -DVERSION=v2.1.0 -DSRC=dir-with-openfsd-client.exe-and-the-licences -DICON=openfsd.ico -DOUT=setup.exe client-setup.nsi
; Per user, no administrator: %LOCALAPPDATA%\Programs\openfsd-client, so the
; client can replace itself and its adapters when it updates (docs/client.md).
; A Start menu entry, openfsd:// links, an optional desktop shortcut and an
; entry in Apps & features. Client adapters are not in it: the client gets
; the one it needs (src/gui/adchan.h) into adapters\ID\VERSION\.

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include "MUI2.nsh"

!define APP "openfsd client"
!define EXE "openfsd-client.exe"
!define LINK_KEY "Software\Classes\openfsd"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\openfsd-client"

Name "${APP}"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\openfsd-client"
InstallDirRegKey HKCU "Software\openfsd-client" "InstallDir"
BrandingText "openfsd ${VERSION}"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Start ${APP}"
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Put a shortcut on the desktop"
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION desktop
; two clicks: the licence (its button installs) and the end
!define MUI_LICENSEPAGE_BUTTON "&Install"
!define MUI_LICENSEPAGE_TEXT_BOTTOM "Choose Install to accept this and install ${APP} for you alone; no administrator is needed."
!insertmacro MUI_PAGE_LICENSE "${SRC}\LICENSE.txt"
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
    File "${SRC}\third-party-licenses.txt"
    WriteUninstaller "$INSTDIR\uninstall.exe"
    CreateShortcut "$SMPROGRAMS\${APP}.lnk" "$INSTDIR\${EXE}"
    CreateShortcut "$SMPROGRAMS\${APP} - Programs and updates.lnk" "$INSTDIR\${EXE}" "--programs"
    WriteRegStr HKCU "Software\openfsd-client" "InstallDir" "$INSTDIR"
    ; join links in a browser (src/gui/request.h reads what comes; the client
    ; writes the same keys when it finds them missing: plat_register_links)
    WriteRegStr HKCU "${LINK_KEY}" "" "URL:openfsd join link"
    WriteRegStr HKCU "${LINK_KEY}" "URL Protocol" ""
    WriteRegStr HKCU "${LINK_KEY}\DefaultIcon" "" '"$INSTDIR\${EXE}",0'
    WriteRegStr HKCU "${LINK_KEY}\shell\open\command" "" '"$INSTDIR\${EXE}" --url "%1"'
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP}"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "openfsd"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${EXE}"
    WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
SectionEnd

Function desktop
    CreateShortcut "$DESKTOP\${APP}.lnk" "$INSTDIR\${EXE}"
FunctionEnd

Section "Uninstall"
    Delete "$INSTDIR\${EXE}"
    Delete "$INSTDIR\${EXE}.old"
    Delete "$INSTDIR\${EXE}.new"
    Delete "$INSTDIR\LICENSE.txt"
    Delete "$INSTDIR\third-party-licenses.txt"
    Delete "$INSTDIR\uninstall.exe"
    RMDir /r "$INSTDIR\adapters"
    RMDir "$INSTDIR"
    Delete "$SMPROGRAMS\${APP}.lnk"
    Delete "$SMPROGRAMS\${APP} - Programs and updates.lnk"
    Delete "$SMPROGRAMS\vPilot (openfsd).lnk"
    Delete "$DESKTOP\${APP}.lnk"
    ; links, unless something else has taken them over
    ReadRegStr $0 HKCU "${LINK_KEY}\shell\open\command" ""
    StrCmp $0 '"$INSTDIR\${EXE}" --url "%1"' 0 +2
        DeleteRegKey HKCU "${LINK_KEY}"
    DeleteRegKey HKCU "${UNINST_KEY}"
    DeleteRegKey HKCU "Software\openfsd-client"
    ; settings and the device key stay in %APPDATA%\openfsd-client
SectionEnd
