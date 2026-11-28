@echo off
rem Set up the MSVC x64 environment. If cl is already on PATH (GitHub Actions
rem via msvc-dev-cmd), do nothing. Otherwise find vcvars64.bat on this machine.
where cl >nul 2>&1
if not errorlevel 1 exit /b 0
set "VCVARS="
for %%P in (
  "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
  "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Enterprise"
  "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Professional"
  "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Community"
) do if not defined VCVARS if exist "%%~P\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%~P\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (
  echo MSVC x64 not found ^(need VS 2022 C++ workload^) >&2
  exit /b 1
)
call "%VCVARS%" >nul 2>&1
exit /b 0
