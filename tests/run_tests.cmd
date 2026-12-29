@echo off
setlocal
if not defined EWDK set "EWDK=H:"
call "%EWDK%\BuildEnv\SetupBuildEnv.cmd" amd64 >nul 2>&1
set "KIT=%EWDK%\Program Files\Windows Kits\10"
set "VER=10.0.28000.0"
set "INCLUDE=%INCLUDE%;%KIT%\Include\%VER%\ucrt;%KIT%\Include\%VER%\um;%KIT%\Include\%VER%\shared"
set "LIB=%LIB%;%KIT%\Lib\%VER%\ucrt\x64;%KIT%\Lib\%VER%\um\x64"
for %%D in ("%~dp0..") do set "ROOT=%%~fD"
set "OUT=%ROOT%\tests\build"
if not exist "%OUT%" mkdir "%OUT%"
echo === ZERO_FP ===
dumpbin /disasm:nobytes "%ROOT%\ARM64\Release\FT3680Touch.sys" > "%OUT%\ft3680.asm" || exit /b 1
python "%ROOT%\..\spacewar-sensors\tests\check_no_fp.py" "%OUT%\ft3680.asm" || exit /b 1
echo === DT2W_TEST ===
cl /nologo /W4 /WX /O2 /Fo"%OUT%\dt2w_test.obj" /Fe:"%OUT%\dt2w_test.exe" "%ROOT%\tests\dt2w_test.c" || exit /b 1
"%OUT%\dt2w_test.exe" || exit /b 1
echo === HID_MT_TEST ===
cl /nologo /W4 /WX /O2 /Fo"%OUT%\hid_mt_test.obj" /Fe:"%OUT%\hid_mt_test.exe" "%ROOT%\tests\hid_mt_test.c" || exit /b 1
"%OUT%\hid_mt_test.exe" || exit /b 1
exit /b 0
