@echo off
setlocal
rem Builds, into build\ (x64, release):
rem   LiquidGlass.exe        the demo (library linked in)
rem   liquidglass.dll/.lib   the library as a DLL with its C API, plus its import library
rem   liquidglass_static.lib the library as a static library (define LG_STATIC when you use it)
rem   minimal.exe            the smallest C++ example
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo vswhere.exe not found - install Visual Studio with the C++ workload & exit /b 1)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (echo Visual Studio not found & exit /b 1)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build\obj\lib mkdir build\obj\lib
if not exist build\obj\dll mkdir build\obj\dll
set CFLAGS=/nologo /std:c++17 /O2 /EHsc /utf-8 /MT /DUNICODE /D_UNICODE /Ilib\include
set LIBFLAGS=%CFLAGS% /W4

rem --- library: static
cl %LIBFLAGS% /c /DLG_STATIC lib\src\liquidglass.cpp lib\src\liquidglass_c.cpp /Fo:build\obj\lib\ || exit /b 1
lib /nologo /OUT:build\liquidglass_static.lib build\obj\lib\liquidglass.obj build\obj\lib\liquidglass_c.obj || exit /b 1

rem --- library: DLL with the C API
cl %LIBFLAGS% /c /DLG_BUILD_DLL lib\src\liquidglass.cpp lib\src\liquidglass_c.cpp /Fo:build\obj\dll\ || exit /b 1
link /nologo /DLL /OUT:build\liquidglass.dll /IMPLIB:build\liquidglass.lib build\obj\dll\liquidglass.obj build\obj\dll\liquidglass_c.obj || exit /b 1

rem --- demo
rc /nologo /i demo /fo build\obj\app.res demo\app.rc || exit /b 1
cl %CFLAGS% /W3 /DLG_STATIC demo\main.cpp build\obj\app.res build\liquidglass_static.lib /Fo:build\obj\ /Fe:build\LiquidGlass.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF || exit /b 1

rem --- minimal C++ example
cl %LIBFLAGS% /DLG_STATIC examples\cpp_minimal\main.cpp build\liquidglass_static.lib /Fo:build\obj\minimal.obj /Fe:build\minimal.exe /link /SUBSYSTEM:WINDOWS || exit /b 1

echo OK: build\LiquidGlass.exe, build\liquidglass.dll, build\liquidglass_static.lib, build\minimal.exe