@echo off
rem Builds build\MacView.exe, and the tests with: build.cmd tests
setlocal
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VS=%%i
if not defined VSCMD_VER call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
if not exist build\obj mkdir build\obj
set FLAGS=/nologo /std:c++20 /O2 /EHsc /MT /MP /W3 /utf-8 /arch:AVX2 /fp:fast /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /D_CRT_SECURE_NO_WARNINGS /Isrc
set LIBS=ws2_32.lib bcrypt.lib d3d11.lib dxgi.lib d3dcompiler.lib user32.lib gdi32.lib comctl32.lib ole32.lib avrt.lib advapi32.lib dwmapi.lib shcore.lib shell32.lib normaliz.lib uuid.lib gdiplus.lib uxtheme.lib dnsapi.lib
set CORE=src\util.cpp src\crypto.cpp src\zlib_lite.cpp src\aac_eld.cpp src\media_proto.cpp src\nvdec.cpp src\render.cpp src\audio.cpp src\files.cpp src\drag.cpp src\ui.cpp src\session.cpp src\bonjour.cpp
cl %FLAGS% /c /Fobuild\obj\ %CORE% src\main.cpp || exit /b 1
set OBJ=build\obj\util.obj build\obj\crypto.obj build\obj\zlib_lite.obj build\obj\aac_eld.obj build\obj\media_proto.obj build\obj\nvdec.obj build\obj\render.obj build\obj\audio.obj build\obj\files.obj build\obj\drag.obj build\obj\ui.obj build\obj\session.obj build\obj\bonjour.obj
rc /nologo /fo build\obj\app.res src\app.rc || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:src\app.manifest /MANIFESTUAC:NO /OUT:build\MacView.exe %OBJ% build\obj\main.obj build\obj\app.res %LIBS% || exit /b 1
if /i not "%1"=="tests" exit /b 0
for %%t in (unit e2e) do (
  cl %FLAGS% /Fobuild\obj\ /Febuild\%%t.exe tests\%%t.cpp %OBJ% %LIBS% mfplat.lib mfuuid.lib gdiplus.lib uxtheme.lib mf.lib mfreadwrite.lib oleaut32.lib || exit /b 1
)
