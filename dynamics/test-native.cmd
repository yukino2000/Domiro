@echo off
setlocal
rem Run from an x64 Visual Studio Native Tools command prompt (C++17, Windows SDK).
where cl.exe >nul 2>nul || (echo cl.exe not found: use the Visual Studio Native Tools prompt. & exit /b 1)
set "src=%~dp0"
set "work=%src%.native-verify-%RANDOM%-%RANDOM%"
mkdir "%work%" || exit /b 1
pushd "%work%" || exit /b 1
set "flags=/nologo /std:c++17 /EHsc /permissive- /W4 /WX /O2 /DNDEBUG"
cl %flags% "%src%local_skeleton.cpp" "%src%joint_chain.cpp" "%src%..\animation\skeleton_animation.cpp" "%src%local_skeleton_tests.cpp" /Fe:local_skeleton_tests.exe
if errorlevel 1 goto failed
local_skeleton_tests.exe
if errorlevel 1 goto failed
cl %flags% "%src%rig_joints.cpp" "%src%animated_rig.cpp" "%src%rig_joints_tests.cpp" "%src%..\animation\skeleton_animation.cpp" /Fe:rig_joints_tests.exe
if errorlevel 1 goto failed
rig_joints_tests.exe
if errorlevel 1 goto failed
cl %flags% /I"%src%..\runtime" /I"%src%..\runtime-host" /I"%src%..\runtime-host\vendor" /I"%src%..\animation" "%src%interactive_rig.cpp" "%src%interactive_rig_tests.cpp" "%src%rig_joints.cpp" "%src%animated_rig.cpp" "%src%joint_chain.cpp" "%src%local_skeleton.cpp" "%src%..\animation\skeleton_animation.cpp" "%src%..\animation\pose_assets.cpp" "%src%..\animation\two_bone_ik.cpp" "%src%..\runtime\render.cpp" /Fe:interactive_rig_tests.exe
if errorlevel 1 goto failed
interactive_rig_tests.exe
if errorlevel 1 goto failed
set "result=0"
goto cleanup
:failed
set "result=1"
:cleanup
popd
rmdir /s /q "%work%"
exit /b %result%
