@echo off
rem ===========================================================================
rem  DFiptvPlayer - build, test and installer in one script.
rem
rem    build.bat          configure + build Release, run tests, make dist\ setup
rem
rem  Result: dist\DFiptvPlayer-<versao>-setup.exe  (the installer, a few MB;
rem  it downloads libVLC from VideoLAN during setup and checks its SHA256).
rem  Needs: Visual Studio 2022 (or Build Tools) with C++, CMake 3.21+, Ninja
rem  (falls back to the Visual Studio generator when Ninja is missing), and
rem  internet access on the first run.
rem ===========================================================================
setlocal EnableExtensions
cd /d "%~dp0"
set "ROOT=%~dp0"
set "BUILD=%ROOT%build"
set "STAGE=%BUILD%\stage"
set "DIST=%ROOT%dist"

rem --- Visual Studio: find vcvars64.bat by itself --------------------------
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS for %%P in ("%ProgramFiles%" "%ProgramFiles(x86)%") do (
    for %%Y in (2022 2026) do (
        for %%E in (Community Professional Enterprise BuildTools) do (
            if not defined VCVARS if exist "%%~P\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%~P\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)
if not defined VCVARS (
    echo [ERRO] Visual Studio com "Desenvolvimento para desktop com C++" nao encontrado.
    exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 (echo [ERRO] vcvars64.bat falhou & exit /b 1)

rem --- CMake + generator -----------------------------------------------------
where cmake >nul 2>&1 || (echo [ERRO] cmake nao esta no PATH & exit /b 1)
set "GEN=Ninja"
where ninja >nul 2>&1 || set "GEN=Visual Studio 17 2022"

echo.
echo === Configurando (Release, %GEN%) ===
if "%GEN%"=="Ninja" (
    cmake -S "%ROOT%." -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release
) else (
    cmake -S "%ROOT%." -B "%BUILD%" -G "%GEN%" -A x64
)
if errorlevel 1 (echo [ERRO] configuracao falhou & exit /b 1)

echo.
echo === Compilando ===
cmake --build "%BUILD%" --config Release --target DFiptvPlayer dfiptv-pack dfiptv-setup
if errorlevel 1 (echo [ERRO] compilacao falhou & exit /b 1)

rem --- testes (parser + storage) -------------------------------------------
echo.
echo === Testes ===
if not exist "%BUILD%\tests" mkdir "%BUILD%\tests"
pushd "%BUILD%\tests"
cl /nologo /std:c++20 /EHsc /utf-8 /W3 /D UNICODE /D _UNICODE /D NOMINMAX /D WIN32_LEAN_AND_MEAN ^
   /I "%ROOT%src" /I "%BUILD%\_deps\nlohmann_json-src\include" ^
   "%ROOT%tests\test_parser_storage.cpp" "%ROOT%src\parser\M3uParser.cpp" "%ROOT%src\storage\Storage.cpp" ^
   "%ROOT%src\core\Util.cpp" "%ROOT%src\core\Log.cpp" "%ROOT%src\core\Http.cpp" ^
   /Fe:test_parser_storage.exe ^
   /link winhttp.lib shell32.lib ole32.lib oleaut32.lib shlwapi.lib user32.lib advapi32.lib ws2_32.lib
if errorlevel 1 (popd & echo [ERRO] testes nao compilaram & exit /b 1)
call ".\test_parser_storage.exe"
set "TESTRC=%errorlevel%"
popd
if not "%TESTRC%"=="0" (echo [ERRO] testes falharam & exit /b 1)

rem --- staging: only what the installer packs --------------------------------
rem The libVLC runtime is NOT staged: setup downloads it from VideoLAN.
echo.
echo === Empacotando ===
set /p VERSION=<"%BUILD%\version.txt"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%" || exit /b 1
if not exist "%BUILD%\bin\DFiptvPlayer.exe" (echo [ERRO] DFiptvPlayer.exe nao foi gerado & exit /b 1)
copy /y "%BUILD%\bin\DFiptvPlayer.exe" "%STAGE%\" || (echo [ERRO] falha ao copiar DFiptvPlayer.exe & exit /b 1)
xcopy /y /e /q "%ROOT%assets\*" "%STAGE%\assets\" >nul
copy /y "%ROOT%README.md" "%STAGE%\" >nul
copy /y "%ROOT%LICENSE" "%STAGE%\" >nul

if not exist "%DIST%" mkdir "%DIST%"
set "SETUP=%DIST%\DFiptvPlayer-%VERSION%-setup.exe"
if exist "%SETUP%" del /q "%SETUP%"
"%BUILD%\bin\dfiptv-pack.exe" "%BUILD%\bin\dfiptv-setup.exe" "%STAGE%" "%SETUP%" %VERSION%
if errorlevel 1 (echo [ERRO] empacotamento falhou & exit /b 1)

echo.
echo [OK] Instalador: %SETUP%
for %%F in ("%SETUP%") do echo      tamanho: %%~zF bytes
if "%~1"=="" pause
exit /b 0
