@echo off
rem Builds the port into build\ with clang-cl and Ninja. Needs Visual Studio with C++ tools, LLVM and CMake.
setlocal
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
if not defined VS echo Visual Studio with the C++ tools was not found. & exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%ProgramFiles%\LLVM\bin;%PATH%
cd /d "%~dp0"
if not exist build\build.ninja cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DENABLE_UPDATER=OFF -DENABLE_DISCORD_RPC=OFF || exit /b 1
cmake --build build %*
