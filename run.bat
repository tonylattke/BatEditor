@echo off
rem ===========================================================================
rem  BatCode - ejecutar en Windows
rem  Uso:   run.bat [archivos o carpeta a abrir]
rem  Compila primero (con build.bat) si el ejecutable no existe o si el codigo
rem  fuente cambio desde la ultima compilacion.
rem  Anade %USERPROFILE%\.local\bin al PATH para que el panel Chat encuentre
rem  Claude Code (claude.exe).
rem ===========================================================================
setlocal EnableExtensions
set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "EXE=%ROOT%\build\windows\BatCode.exe"

set "NEEDS_BUILD=0"
if not exist "%EXE%" (
    set "NEEDS_BUILD=1"
) else (
    rem Hay algun archivo en src\, CMakeLists.txt o vcpkg.json mas nuevo que el .exe?
    powershell -NoProfile -ExecutionPolicy Bypass -Command "$exe = (Get-Item -LiteralPath '%EXE%').LastWriteTimeUtc; $files = @(Get-ChildItem -LiteralPath '%ROOT%\src' -Recurse -File) + @(Get-Item -LiteralPath '%ROOT%\CMakeLists.txt', '%ROOT%\vcpkg.json'); if ($files | Where-Object { $_.LastWriteTimeUtc -gt $exe }) { exit 1 } else { exit 0 }"
    if errorlevel 1 set "NEEDS_BUILD=1"
)

rem La primera compilacion tambien instala Claude Code; las siguientes no lo intentan de nuevo
set "BUILD_ARGS=--no-pause"
if exist "%EXE%" set "BUILD_ARGS=--no-pause --no-claude"
if "%NEEDS_BUILD%"=="1" (
    echo Compilando BatCode con build.bat...
    call "%ROOT%\build.bat" %BUILD_ARGS%
    if errorlevel 1 (
        echo No se pudo compilar BatCode.
        pause
        exit /b 1
    )
)

set "PATH=%USERPROFILE%\.local\bin;%PATH%"
where claude >nul 2>&1
if errorlevel 1 echo AVISO: no se encontro Claude Code ^(claude^). El editor funciona igual; el panel Chat ofrecera instalarlo.

start "" "%EXE%" %*
endlocal
