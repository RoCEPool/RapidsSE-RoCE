@echo off
rem Downloads the official Qwen3-0.6B GGUF (Apache-2.0, 639 MB) into this folder and checks its SHA256.
rem For Windows hosts; run_qwen_local.py downloads the same file by itself where the network allows it.
cd /d "%~dp0"
set F=Qwen3-0.6B-Q8_0.gguf
set H=9465e63a22add5354d9bb4b99e90117043c7124007664907259bd16d043bb031
if exist %F% goto check
echo Downloading from ModelScope...
curl.exe -L --fail -o %F% "https://www.modelscope.cn/models/Qwen/Qwen3-0.6B-GGUF/resolve/master/%F%"
if errorlevel 1 (
  echo ModelScope failed, trying Hugging Face...
  curl.exe -L --fail -o %F% "https://huggingface.co/Qwen/Qwen3-0.6B-GGUF/resolve/main/%F%"
)
:check
certutil -hashfile %F% SHA256 | findstr /i %H% >nul
if errorlevel 1 (
  echo FAILED: the file is missing or its SHA256 is not the official one. It was not accepted.
  if exist %F% ren %F% %F%.bad
) else (
  echo OK: %F% is the official file.
)
