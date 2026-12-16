@echo off
rem Build present-bench with MSVC (x64). Works from a plain shell (locates VS via
rem vswhere) or from an existing "x64 Native Tools" prompt.
rem Output: build\present-bench\present-bench.exe
setlocal
set "HERE=%~dp0"
if defined VSCMD_VER goto build
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto novs
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto novs
call "%VSDIR%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul || exit /b 1

:build
set "OUT=%HERE%..\..\build\present-bench"
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /std:c++17 /O2 /W4 /EHsc /MT /DUNICODE /D_UNICODE "%HERE%present_bench.cpp" /Fo"%OUT%\present_bench.obj" /Fe"%OUT%\present-bench.exe" /link /SUBSYSTEM:CONSOLE d3d12.lib dxgi.lib user32.lib
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /W4 /EHsc /MT /DUNICODE /D_UNICODE "%HERE%wgl_bench.cpp" /Fo"%OUT%\wgl_bench.obj" /Fe"%OUT%\wgl-bench.exe" /link user32.lib gdi32.lib opengl32.lib
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /W4 /EHsc /MT /DUNICODE /D_UNICODE /I"%HERE%..\..\Plugins\Graphics\RendererVulkan" "%HERE%vulkan_bench.cpp" /Fo"%OUT%\vulkan_bench.obj" /Fe"%OUT%\vulkan-bench.exe" /link user32.lib
exit /b %ERRORLEVEL%

:novs
echo present-bench: Visual Studio C++ x64 tools not found
exit /b 1
