@echo off
rem AETHER AR -- opens the AETHER AR window (play, settings, headset status). See ar\README.md.
rem (/min outside, hidden inside: on Windows 11 a normal start leaves a Windows Terminal window in the taskbar, and
rem closing it closed AETHER AR -- the shortcut and Setup start it the same way)
start "" /min powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0ar\AetherAR.ps1"
