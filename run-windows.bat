@REM SPDX-FileCopyrightText: 2026 Reese Norris
@REM SPDX-License-Identifier: MIT

@echo off
rem Run openfsd.exe from this folder. Build it with "make windows", or take the
rem openfsd-windows artifact from CI. The database (openfsd.db) is created next
rem to this script; the first start prints the administrator password once.
rem Extra arguments are passed on, e.g.: run-windows.bat --http 127.0.0.1:8000
setlocal
cd /d "%~dp0"
if not exist "%~dp0openfsd.exe" (
    echo openfsd.exe not found next to this script. Build it with "make windows".
    exit /b 1
)
title openfsd
"%~dp0openfsd.exe" --db "%~dp0openfsd.db" %*
