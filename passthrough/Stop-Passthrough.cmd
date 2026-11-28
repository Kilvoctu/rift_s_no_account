@echo off
rem Stop overlay, frame server and watchdog. UAC is needed to stop the overlay.
echo UAC incoming - needed to stop the elevated overlay.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\request_elevation.ps1" -Script "%~dp0tools\stop.ps1" -Wait
