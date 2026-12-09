@echo off
rem Build re3coop.dll as a 32-bit DLL.
rem Works from any prompt: if the 32-bit compiler isn't set up yet, this finds
rem Visual Studio / Build Tools with vswhere and loads the x86 environment.
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if errorlevel 1 goto setup
rem cl is on PATH; make sure it targets x86 (the game is 32-bit)
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x86" if defined VSCMD_ARG_TGT_ARCH goto setup
goto build

:setup
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo ERROR: vswhere.exe not found. Install Visual Studio Build Tools with "Desktop development with C++".
    exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
    echo ERROR: No Visual Studio installation with the C++ tools was found.
    exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 (
    echo ERROR: Could not set up the x86 compiler environment.
    exit /b 1
)

:build
if not exist ..\build mkdir ..\build
cl /nologo /O2 /LD /EHsc /W3 re3coop.cpp /Fo..\build\ /Fe..\build\re3coop.dll user32.lib ws2_32.lib
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)
echo BUILD OK: build\re3coop.dll
