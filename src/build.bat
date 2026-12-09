@echo off
rem Build re3coop.dll as a 32-bit DLL.
rem Run this from "x86 Native Tools Command Prompt for VS".
cd /d "%~dp0"
if not exist ..\build mkdir ..\build
cl /nologo /O2 /LD /EHsc /W3 re3coop.cpp /Fo..\build\ /Fe..\build\re3coop.dll user32.lib
