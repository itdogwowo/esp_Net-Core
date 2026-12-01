@echo off
REM ===========================================================================
REM  sched_test - NCSCHED codec (binary cache for /schedule.json)
REM
REM   run.bat            build + run (auto pick cl / gcc)
REM   run.bat cl|gcc     pick compiler
REM
REM  Pure C: firmware/components/tasks/schedule/nc_sched_fmt.c (no ESP-IDF).
REM ===========================================================================
setlocal EnableExtensions
cd /d "%~dp0\..\..\.."

set "SF=firmware\components\tasks\schedule"
set "T=tools\hosttest\sched_test"
set "OUT=%T%\build"
set "SRCS=%SF%\nc_sched_fmt.c %T%\sched_test.c"
set "INC=/I%SF%\include /Itools\hosttest\pxLayer_test\include"

if not exist "%OUT%" mkdir "%OUT%"

if "%1"=="gcc" goto gcc
if "%1"=="cl" goto cl
where cl >nul 2>&1 && goto cl
goto gcc

:cl
echo [sched_test] MSVC
cl /nologo /utf-8 /std:c17 /W3 %INC% /Fe:"%OUT%\sched_test.exe" /Fo:"%OUT%\\" %SRCS%
if errorlevel 1 exit /b 1
"%OUT%\sched_test.exe"
exit /b %ERRORLEVEL%

:gcc
echo [sched_test] gcc
gcc -std=c17 -Wall -Wextra -Werror -O2 %INC% -o "%OUT%\sched_test.exe" %SRCS%
if errorlevel 1 exit /b 1
"%OUT%\sched_test.exe"
exit /b %ERRORLEVEL%
