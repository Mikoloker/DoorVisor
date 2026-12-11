@echo off
chcp 65001 >nul
setlocal enabledelayedexpansion
cd /d "%~dp0"

REM Формируем имя папки сборки: build_ГГГГ-ММ-ДД_ЧЧ-ММ
REM (wmic в новых версиях Windows удалён, поэтому используем PowerShell)
for /f %%I in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HH-mm"') do set BUILD_NAME=build_%%I

set PATH=C:\msys64\ucrt64\bin;C:\msys64\usr\bin;%PATH%

REM Убеждаемся, что родительская папка build существует
if not exist build mkdir build

REM Создаём папку с датой ВНУТРИ build
set BUILD_PATH=build\%BUILD_NAME%
echo Создаю папку сборки: %BUILD_PATH%
mkdir "%BUILD_PATH%"
if errorlevel 1 (
    echo Не удалось создать папку сборки.
    pause
    exit /b 1
)
cd "%BUILD_PATH%"

cmake ..\.. -G "Ninja" ^
  -DCMAKE_CXX_COMPILER="C:/msys64/ucrt64/bin/g++.exe" ^
  -DCMAKE_C_COMPILER="C:/msys64/ucrt64/bin/gcc.exe" ^
  -DCMAKE_MAKE_PROGRAM="C:/msys64/ucrt64/bin/ninja.exe"
if errorlevel 1 goto :fail

cmake --build .
if errorlevel 1 goto :fail

cd ..\..
echo.
echo Готово: %BUILD_PATH%\DoorVisor.exe
pause
exit /b 0

:fail
echo.
echo Сборка завершилась с ошибкой.
pause
exit /b 1
