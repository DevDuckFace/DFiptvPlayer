@echo off
rem ===========================================================================
rem  DFiptvPlayer - build, test and installer in one script.
rem
rem    build.bat          clean + configure + build Release, run tests, make dist\ setup
rem    build.bat tinyasr  only the optional speech program (tinyasr\, GPL, needs Rust);
rem                       makes dist\dfiptv-tinyasr-1.zip. The normal build does not need it.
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

rem --- programa opcional TinyASR: nome, SHA256 e tamanho fixos no app ---------
set "TINYH=%ROOT%src\subtitles\TinyPacks.h"
if not exist "%TINYH%" (echo [ERRO] falta "%TINYH%" & exit /b 1)
set "TINYFILE="
set "TINYSHA="
set "TINYBYTES="
for /f "tokens=2 delims==;" %%A in ('findstr /c:"kTinyZip =" "%TINYH%"') do for %%B in (%%A) do set "TINYFILE=%%~B"
for /f "tokens=2 delims==;" %%A in ('findstr /c:"kTinyZipSha256 =" "%TINYH%"') do for %%B in (%%A) do set "TINYSHA=%%~B"
for /f "tokens=2 delims==;" %%A in ('findstr /c:"kTinyZipBytes =" "%TINYH%"') do for %%B in (%%A) do set "TINYBYTES=%%~B"
if not defined TINYFILE (echo [ERRO] nao achei kTinyZip em "%TINYH%" & exit /b 1)
set "TINYZIP=%DIST%\%TINYFILE%"
if /i "%~1"=="tinyasr" goto tinyasr
call :conferir_tinyasr
if errorlevel 1 exit /b 1

rem --- CMake + generator -----------------------------------------------------
where cmake >nul 2>&1 || (echo [ERRO] cmake nao esta no PATH & exit /b 1)
set "GEN=Ninja"
where ninja >nul 2>&1 || set "GEN=Visual Studio 17 2022"

rem --- comeca do zero: apaga tudo em build\ menos as fontes baixadas (_deps) ---
rem Objetos velhos ja causaram defeito. _deps\*-build tem objetos do GLFW.
if exist "%BUILD%" (
    for /d %%D in ("%BUILD%\*") do if /i not "%%~nxD"=="_deps" rmdir /s /q "%%D"
    del /q "%BUILD%\*" >nul 2>&1
    for /d %%D in ("%BUILD%\_deps\*-build") do rmdir /s /q "%%D"
)
set "LEFT="
for /d %%D in ("%BUILD%\*") do if /i not "%%~nxD"=="_deps" set "LEFT=%%D"
for %%F in ("%BUILD%\*") do set "LEFT=%%F"
for /d %%D in ("%BUILD%\_deps\*-build") do set "LEFT=%%D"
if defined LEFT (echo [ERRO] nao consegui limpar "%LEFT%". Feche o app ou outro build e tente de novo & exit /b 1)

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

rem --- testes: compilados juntos (/MP) e rodados ao mesmo tempo; nenhum depende do outro ---
echo.
echo === Testes ===
if not exist "%BUILD%\tests" mkdir "%BUILD%\tests"
pushd "%BUILD%\tests"
cl /nologo /c /MP /O2 /std:c++20 /EHsc /utf-8 /W3 /D UNICODE /D _UNICODE /D NOMINMAX /D WIN32_LEAN_AND_MEAN /D _CRT_SECURE_NO_WARNINGS ^
   /I "%ROOT%src" /I "%ROOT%tests" /I "%BUILD%\_deps\nlohmann_json-src\include" ^
   "%ROOT%tests\test_parser_storage.cpp" "%ROOT%tests\test_checker.cpp" ^
   "%ROOT%tests\test_i18n.cpp" "%ROOT%tests\test_subtitles.cpp" "%ROOT%src\core\I18n.cpp" ^
   "%ROOT%src\parser\M3uParser.cpp" "%ROOT%src\storage\Storage.cpp" "%ROOT%src\checker\ChannelChecker.cpp" ^
   "%ROOT%src\core\Util.cpp" "%ROOT%src\core\Log.cpp" "%ROOT%src\core\Http.cpp"
if errorlevel 1 (popd & echo [ERRO] testes nao compilaram & exit /b 1)
for %%T in (test_parser_storage test_checker) do (
    link /nologo /OUT:%%T.exe %%T.obj M3uParser.obj Storage.obj ChannelChecker.obj Util.obj Log.obj Http.obj ^
         winhttp.lib shell32.lib ole32.lib oleaut32.lib shlwapi.lib user32.lib advapi32.lib ws2_32.lib psapi.lib
    if errorlevel 1 (popd & echo [ERRO] %%T nao linkou & exit /b 1)
)
link /nologo /OUT:test_i18n.exe test_i18n.obj I18n.obj user32.lib || (popd & echo [ERRO] test_i18n nao linkou & exit /b 1)
link /nologo /OUT:test_subtitles.exe test_subtitles.obj || (popd & echo [ERRO] test_subtitles nao linkou & exit /b 1)

rem Cada um grava a saida em .log e, ao terminar, o codigo em .rc.
set "TESTS=test_parser_storage test_checker test_i18n test_subtitles"
for %%T in (%TESTS%) do start "" /b cmd /v:on /c ".\%%T.exe "%ROOT%src" > %%T.log 2>&1 <nul & echo !errorlevel!> %%T.tmp & ren %%T.tmp %%T.rc"
set /a VOLTAS=0
:esperar
set "FALTA="
for %%T in (%TESTS%) do if not exist %%T.rc set "FALTA=%%T"
if not defined FALTA goto conferir
set /a VOLTAS+=1
if %VOLTAS% geq 240 (popd & echo [ERRO] %FALTA% nao terminou em 4 minutos & exit /b 1)
ping -n 2 127.0.0.1 >nul
goto esperar
:conferir
set /a PASSARAM=0
for %%T in (%TESTS%) do (
    type %%T.log
    for /f "usebackq" %%C in ("%%T.rc") do if "%%C"=="0" (set /a PASSARAM+=1 >nul) else (echo [ERRO] %%T falhou: codigo %%C)
)
popd
if not "%PASSARAM%"=="4" (echo [ERRO] so %PASSARAM% de 4 testes passaram & exit /b 1)

rem --- staging: only what the installer packs --------------------------------
rem The libVLC runtime is NOT staged: setup downloads it from VideoLAN.
echo.
echo === Empacotando ===
set /p VERSION=<"%BUILD%\version.txt"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%" || exit /b 1
if not exist "%BUILD%\bin\DFiptvPlayer.exe" (echo [ERRO] DFiptvPlayer.exe nao foi gerado & exit /b 1)
copy /y "%BUILD%\bin\DFiptvPlayer.exe" "%STAGE%\" || (echo [ERRO] falha ao copiar DFiptvPlayer.exe & exit /b 1)
copy /y "%BUILD%\bin\dfiptv-legenda.exe" "%STAGE%\" >nul || (echo [ERRO] falha ao copiar dfiptv-legenda.exe & exit /b 1)
xcopy /y /e /q "%ROOT%assets\*" "%STAGE%\assets\" >nul
xcopy /y /e /q "%ROOT%licenses\*" "%STAGE%\licenses\" >nul || (echo [ERRO] falha ao copiar licenses & exit /b 1)
rem plugin de audio da legenda: e nosso, entao vai no instalador (os do VLC, nao).
mkdir "%STAGE%\plugins\audio_filter" || exit /b 1
copy /y "%BUILD%\tap\libdfiptv_tap_plugin.dll" "%STAGE%\plugins\audio_filter\" >nul || (echo [ERRO] falha ao copiar o plugin de audio & exit /b 1)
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

rem ===========================================================================
rem  build.bat tinyasr: programa separado, GPL-3.0-or-later, sem nada do app.
rem  Rust: variavel DFIPTV_CARGO com o caminho do cargo.exe, ou cargo no PATH.
rem ===========================================================================
:tinyasr
set "TINY=%ROOT%tinyasr"
set "TINYNEW=%TINY%\out\%TINYFILE%"
for %%F in (build.bat LICENSE SOURCE.txt tinyasr\Cargo.toml tinyasr\Cargo.lock) do if not exist "%TINY%\%%F" (echo [ERRO] falta "%TINY%\%%F" & exit /b 1)
rem Pasta do Rust: a que tem bin\cargo.exe. Vazia = o cargo do PATH. TINYASR_LIB = biblioteca ja compilada, sem Rust.
set "RUSTDIR="
if defined TINYASR_LIB goto compilar_tinyasr
if defined DFIPTV_CARGO goto cargo_da_variavel
where cargo >nul 2>&1 && goto compilar_tinyasr
echo [ERRO] Rust nao encontrado. Instale em https://rustup.rs ou aponte o cargo.exe:
echo        set DFIPTV_CARGO=C:\pasta\bin\cargo.exe
exit /b 1
:cargo_da_variavel
if not exist "%DFIPTV_CARGO%" (echo [ERRO] DFIPTV_CARGO aponta para um arquivo que nao existe: "%DFIPTV_CARGO%" & exit /b 1)
for %%C in ("%DFIPTV_CARGO%") do for %%D in ("%%~dpC..") do set "RUSTDIR=%%~fD"
if not exist "%RUSTDIR%\bin\cargo.exe" (echo [ERRO] DFIPTV_CARGO precisa terminar em \bin\cargo.exe: "%DFIPTV_CARGO%" & exit /b 1)
:compilar_tinyasr
echo.
echo === Compilando o TinyASR ===
call "%TINY%\build.bat" "%RUSTDIR%"
if errorlevel 1 (echo [ERRO] tinyasr nao compilou & exit /b 1)
if not exist "%TINYNEW%" (echo [ERRO] "%TINYNEW%" nao foi gerado & exit /b 1)
if not exist "%DIST%" mkdir "%DIST%"
copy /y "%TINYNEW%" "%TINYZIP%" >nul || (echo [ERRO] nao consegui criar "%TINYZIP%" & exit /b 1)
call :medir_tinyasr
echo.
echo [OK] TinyASR: %TINYZIP%
echo      SHA256:  %ZIPSHA%
echo      tamanho: %ZIPBYTES% bytes
if /i "%ZIPSHA%"=="%TINYSHA%" if "%ZIPBYTES%"=="%TINYBYTES%" exit /b 0
echo      [AVISO] diferente do que esta em src\subtitles\TinyPacks.h: atualize SHA256 e tamanho la,
echo              senao o app e o instalador recusam este arquivo.
exit /b 0

rem O zip e opcional no build normal; se existir, tem de ser o que o app espera.
:conferir_tinyasr
if not exist "%TINYZIP%" exit /b 0
call :medir_tinyasr
if /i "%ZIPSHA%"=="%TINYSHA%" if "%ZIPBYTES%"=="%TINYBYTES%" (echo [OK] %TINYFILE% confere com o app & exit /b 0)
echo [ERRO] dist\%TINYFILE% nao e o que o app espera ^(src\subtitles\TinyPacks.h^):
echo        arquivo: %ZIPSHA% %ZIPBYTES%
echo        app:     %TINYSHA% %TINYBYTES%
exit /b 1

:medir_tinyasr
set "ZIPSHA="
for /f "skip=1 delims=" %%H in ('certutil -hashfile "%TINYZIP%" SHA256') do if not defined ZIPSHA set "ZIPSHA=%%H"
set "ZIPSHA=%ZIPSHA: =%"
for %%F in ("%TINYZIP%") do set "ZIPBYTES=%%~zF"
exit /b 0
