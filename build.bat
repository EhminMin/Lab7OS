@echo off
rem Release build with MSVC (Visual Studio / Build Tools)
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul

if not exist bin mkdir bin
if not exist obj mkdir obj
set FLAGS=/nologo /std:c++17 /EHsc /O2 /W4 /utf-8 /MT /D_CRT_SECURE_NO_WARNINGS
cl %FLAGS% src\server\server.cpp /Fo:obj\ /Fe:bin\server.exe || exit /b 1
cl %FLAGS% src\history\history.cpp /Fo:obj\ /Fe:bin\history.exe || exit /b 1
cl %FLAGS% src\client\client.cpp /Fo:obj\ /Fe:bin\client.exe || exit /b 1
cl %FLAGS% src\loadtest\loadtest.cpp /Fo:obj\ /Fe:bin\loadtest.exe || exit /b 1
echo BUILD OK
