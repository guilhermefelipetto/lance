@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio C++ Build Tools nao encontrado.
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "OUT=%~1"
if "%OUT%"=="" set "OUT=lance.exe"
if not exist build mkdir build
cl /nologo /std:c++20 /O2 /EHsc /W3 /MT /MP /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0A00 ^
   /Isrc src\core\*.cpp src\win\*.cpp /Fobuild\ /Fe:%OUT% ^
   /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib d3d11.lib dxgi.lib d3dcompiler.lib ole32.lib oleaut32.lib ^
   shell32.lib mfplat.lib mfreadwrite.lib mfuuid.lib winmm.lib version.lib advapi32.lib propsys.lib
if errorlevel 1 exit /b 1
echo OK: %OUT%
