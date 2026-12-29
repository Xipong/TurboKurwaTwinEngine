@echo off
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT exit /b 1
call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
if not exist "%VSROOT%\VC\Tools\Llvm\x64\bin\clang-cl.exe" exit /b 1
cmake -S . -B build -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release -G Ninja "-DCMAKE_CXX_COMPILER=%VSROOT%\VC\Tools\Llvm\x64\bin\clang-cl.exe" -DCMAKE_CXX_COMPILER_LAUNCHER=sccache
if errorlevel 1 exit /b 1
cmake --build build --parallel 3 --config Release
if errorlevel 1 exit /b 1
exit /b 0
