@echo off
setlocal

rem Build ncguard-unpacker (Release | x64) and compress the artifacts with UPX into x64\packed.
rem Extra arguments are handed to MSBuild, e.g. "build.cmd /t:Rebuild". Run MSBuild directly if
rem you ever want a build without the compression step.
rem
rem Prerequisites (once):
rem   vcpkg install unicorn:x64-windows-static-md --overlay-ports=vcpkg-ports   (console build)
rem   vcpkg install unicorn:x64-windows-static    --overlay-ports=vcpkg-ports   (DLL, /MT)
rem
rem Visual Studio 2026 no longer imports the "classic" vcpkg integration that this project is
rem written for (the VcpkgTriplet property in the vcxproj), so this script points MSBuild at
rem vcpkg.targets explicitly.

set "ROOT=%~dp0"
if not defined VCPKG_ROOT set "VCPKG_ROOT=E:\Build\vcpkg"

if not exist "%VCPKG_ROOT%\scripts\buildsystems\msbuild\vcpkg.targets" (
  echo [error] vcpkg not found at "%VCPKG_ROOT%".
  echo         Set VCPKG_ROOT, then install the dependencies:
  echo         vcpkg install unicorn:x64-windows-static-md --overlay-ports="%ROOT%vcpkg-ports"
  echo         vcpkg install unicorn:x64-windows-static    --overlay-ports="%ROOT%vcpkg-ports"
  exit /b 1
)

if not exist "%VCPKG_ROOT%\installed\x64-windows-static-md\include\unicorn\unicorn.h" (
  echo [error] unicorn is not installed for x64-windows-static-md ^(console build^).
  echo         vcpkg install unicorn:x64-windows-static-md --overlay-ports="%ROOT%vcpkg-ports"
  exit /b 1
)

if not exist "%VCPKG_ROOT%\installed\x64-windows-static\include\unicorn\unicorn.h" (
  echo [error] unicorn is not installed for x64-windows-static ^(DLL build^).
  echo         vcpkg install unicorn:x64-windows-static --overlay-ports="%ROOT%vcpkg-ports"
  exit /b 1
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [error] vswhere.exe not found; is Visual Studio installed?
  exit /b 1
)

set "MSBUILD="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set "MSBUILD=%%i"
if not defined MSBUILD (
  echo [error] MSBuild not found.
  exit /b 1
)

"%MSBUILD%" "%ROOT%ncguard-unpacker.sln" /m /nologo /v:minimal ^
  /p:Configuration=Release /p:Platform=x64 ^
  /p:VcpkgRoot="%VCPKG_ROOT%" ^
  /p:CustomAfterMicrosoftCommonTargets="%VCPKG_ROOT%\scripts\buildsystems\msbuild\vcpkg.targets" %*

if errorlevel 1 exit /b 1

echo.
echo Built: %ROOT%x64\Release\ncguard-unpacker.exe
echo        %ROOT%x64\Release\ncguard-unpacker.dll

rem ---- compression ----------------------------------------------------------------
rem UPX is not a build dependency: when it is missing this step is skipped, not failed.
rem The variable is called UPX_EXE because upx.exe reads UPX as its own option string.

if not defined UPX_EXE set "UPX_EXE=upx"
"%UPX_EXE%" --version >nul 2>nul
if errorlevel 1 (
  echo.
  echo [info] upx not found; skipped compression. Set UPX_EXE to enable it, e.g.
  echo        set "UPX_EXE=E:\Build\bns_multi_Go\upx\upx.exe"
  exit /b 0
)

set "DST=%ROOT%x64\packed"
if exist "%DST%" rd /s /q "%DST%"
mkdir "%DST%"
copy /y "%ROOT%x64\Release\ncguard-unpacker.exe" "%DST%" >nul
copy /y "%ROOT%x64\Release\ncguard-unpacker.dll" "%DST%" >nul

"%UPX_EXE%" --best --lzma "%DST%\ncguard-unpacker.exe" "%DST%\ncguard-unpacker.dll"
if errorlevel 1 exit /b 1

echo.
echo Packed: %DST%
exit /b 0
