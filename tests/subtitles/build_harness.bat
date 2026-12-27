@echo off
rem Compila o programa de teste do pacote da legenda.  Uso: build_harness.bat <pasta de saida>
setlocal
set "ROOT=%~dp0..\.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%I\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist "%~1" mkdir "%~1"
cd /d "%~1"
cl /nologo /MP /O2 /std:c++20 /EHsc /utf-8 /W4 /permissive- /wd4100 /D UNICODE /D _UNICODE /D NOMINMAX /D WIN32_LEAN_AND_MEAN /D _CRT_SECURE_NO_WARNINGS /I "%ROOT%\src" /I "%ROOT%\installer\src" ^
   "%ROOT%\tests\subtitles\pack_harness.cpp" "%ROOT%\installer\src\SubtitlePack.cpp" "%ROOT%\src\core\Util.cpp" "%ROOT%\src\core\Log.cpp" ^
   /Fe:pack_harness.exe /link winhttp.lib shell32.lib ole32.lib shlwapi.lib user32.lib advapi32.lib
exit /b %errorlevel%
