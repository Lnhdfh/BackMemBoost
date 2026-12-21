@echo off
setlocal
cd /d "%~dp0"
if not exist .build mkdir .build
zig rc /fo .build\BackMemBoost.res BackMemBoost.rc || exit /b 1
zig cc -target x86_64-windows-gnu -std=c11 -Oz -Wall -Wextra -Werror -c BackMemBoost.c -o .build\BackMemBoost.obj || exit /b 1
zig cc -target x86_64-windows-gnu -Oz -nostdlib -Wl,-e,entry -Wl,--subsystem,windows -s .build\BackMemBoost.obj .build\BackMemBoost.res -lkernel32 -luser32 -lgdi32 -ladvapi32 -ldwmapi -lshell32 -o BackMemBoost.exe || exit /b 1
