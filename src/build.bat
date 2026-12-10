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

rem The dsound.dll stand-in that loads re3coop.dll when the game starts.
cl /nologo /O2 /LD /EHsc /W3 dsound_loader.cpp /Fo..\build\ /Fe..\build\dsound.dll /link /DEF:dsound_loader.def user32.lib
if errorlevel 1 (
    echo BUILD FAILED: dsound.dll
    exit /b 1
)
echo BUILD OK: build\dsound.dll

rem Install both into the game folder: RE3_DIR if set, else the GOG defaults.
set "GAME_DIR="
if defined RE3_DIR if exist "%RE3_DIR%\ResidentEvil3.exe" set "GAME_DIR=%RE3_DIR%"
if not defined GAME_DIR if exist "%ProgramFiles(x86)%\GOG Galaxy\Games\Resident Evil 3\ResidentEvil3.exe" set "GAME_DIR=%ProgramFiles(x86)%\GOG Galaxy\Games\Resident Evil 3"
if not defined GAME_DIR if exist "%ProgramFiles%\GOG Galaxy\Games\Resident Evil 3\ResidentEvil3.exe" set "GAME_DIR=%ProgramFiles%\GOG Galaxy\Games\Resident Evil 3"
if not defined GAME_DIR goto nogame
rem Don't overwrite a dsound.dll that isn't ours: if there's a dsound.dll but
rem no re3coop.dll yet, some other mod or wrapper put it there.
if exist "%GAME_DIR%\dsound.dll" if not exist "%GAME_DIR%\re3coop.dll" goto foreign
copy /y ..\build\re3coop.dll "%GAME_DIR%\re3coop.dll" >nul 2>nul
if errorlevel 1 goto locked
copy /y ..\build\dsound.dll "%GAME_DIR%\dsound.dll" >nul 2>nul
if errorlevel 1 goto locked
echo INSTALLED into the game folder: %GAME_DIR%
exit /b 0

:nogame
echo NOT INSTALLED: game folder not found. Set RE3_DIR to the folder with ResidentEvil3.exe.
exit /b 0
:foreign
echo NOT INSTALLED: the game folder already has a dsound.dll that isn't ours. Leaving it alone.
exit /b 0
:locked
echo INSTALL FAILED: could not copy into the game folder. Close the game first (it locks the DLLs).
exit /b 1
