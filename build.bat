@echo off
setlocal
rem Builds build\LiquidGlass.exe with the newest installed Visual Studio (x64, release).
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo vswhere.exe not found - install Visual Studio with the C++ workload & exit /b 1)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (echo Visual Studio not found & exit /b 1)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
rc /nologo /fo build\app.res app.rc || exit /b 1
cl /nologo /std:c++17 /O2 /GL /EHsc /utf-8 /W3 /MT /DUNICODE /D_UNICODE main.cpp build\app.res ^
   /Fo:build\ /Fe:build\LiquidGlass.exe /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF || exit /b 1
echo OK: build\LiquidGlass.exe
