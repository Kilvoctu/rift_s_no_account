@echo off
setlocal
set "ROOT=%~dp0"
call "%ROOT%vcvars.cmd"
if errorlevel 1 (echo VCVARS FAILED & exit /b 1)
cd /d "%ROOT%"
if not exist "%ROOT%..\bin" mkdir "%ROOT%..\bin"
cl /nologo /W3 /EHsc /std:c++17 /O2 /MD ^
    /D_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS ^
    /D_CRT_SECURE_NO_WARNINGS ^
    camera_fs_diag.cpp ^
    /link windowsapp.lib ole32.lib hid.lib setupapi.lib ^
    /OUT:"%ROOT%..\bin\camera_fs_diag.exe"
if errorlevel 1 (echo BUILD FAILED: camera_fs_diag & exit /b 1)
echo BUILD OK: camera_fs_diag.exe
