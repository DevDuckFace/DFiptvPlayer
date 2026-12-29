@echo off
rem Builds out\dfiptv-tinyasr.exe and out\dfiptv-tinyasr-1.zip. See README.md.
rem   build.bat [folder of the Rust toolchain, with bin\cargo.exe and bin\rustc.exe]
setlocal
set "ROOT=%~dp0"
set "OUT=%ROOT%out"
set "CARGO=cargo"
if not "%~1"=="" (
    set "CARGO=%~1\bin\cargo.exe"
    set "RUSTC=%~1\bin\rustc.exe"
)
where cl >nul 2>&1 && goto :compiler
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" echo Visual Studio Build Tools not found.& exit /b 1
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
:compiler
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

rem TINYASR_LIB: an already built library, to skip Rust.
if not defined TINYASR_LIB (
    set "TINYASR_LIB=%OUT%\rust\release\tinyasr.lib"
    set "CARGO_TARGET_DIR=%OUT%\rust"
    set "RUSTFLAGS=-Ctarget-feature=+crt-static"
    pushd "%ROOT%tinyasr"
    "%CARGO%" rustc --release --offline --locked --features c-api --lib --crate-type staticlib || (popd & exit /b 1)
    popd
)
cl /nologo /Fo"%OUT%\obj\\" /O2 /std:c++20 /EHsc /utf-8 /W4 /WX /permissive- /MT /D NOMINMAX /D WIN32_LEAN_AND_MEAN "%ROOT%src\main.cpp" /Fe:"%OUT%\dfiptv-tinyasr.exe" /link "%TINYASR_LIB%" kernel32.lib ntdll.lib userenv.lib ws2_32.lib dbghelp.lib synchronization.lib /MANIFEST:EMBED /MANIFESTINPUT:"%ROOT%src\utf8.manifest" || exit /b 1
copy /y "%ROOT%LICENSE" "%OUT%\LICENSE" >nul || exit /b 1
copy /y "%ROOT%SOURCE.txt" "%OUT%\SOURCE.txt" >nul || exit /b 1
if exist "%OUT%\dfiptv-tinyasr-1.zip" del "%OUT%\dfiptv-tinyasr-1.zip"
"%SystemRoot%\System32\tar.exe" -a -c -f "%OUT%\dfiptv-tinyasr-1.zip" -C "%OUT%" dfiptv-tinyasr.exe LICENSE SOURCE.txt || exit /b 1
certutil -hashfile "%OUT%\dfiptv-tinyasr-1.zip" SHA256
