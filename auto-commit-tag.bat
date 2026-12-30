@echo off
setlocal EnableExtensions DisableDelayedExpansion

REM ============================================================================
REM  TriadLink Core - Auto Per-File Git Commit & Tag Generator
REM  Usage:
REM    auto-commit-tag.bat [tag-name] [commit-prefix] [branch-name]
REM  Examples:
REM    auto-commit-tag.bat
REM    auto-commit-tag.bat v0.3.0-desktop-c-app feat feat/desktop-c-app
REM    set DRY_RUN=1 && auto-commit-tag.bat v1.0.1 fix
REM  Guarantee:
REM    If a folder contains 4 changed/untracked files, this script creates
REM    4 SEPARATE git commits (strictly one file per commit), then tags HEAD.
REM ============================================================================

set "TAG_NAME=%~1"
set "COMMIT_PREFIX=%~2"
set "BRANCH_NAME=%~3"

if "%COMMIT_PREFIX%"=="" set "COMMIT_PREFIX=feat"

REM Verify git is installed
where git >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Git is not installed or not found in PATH.
    exit /b 1
)

REM Verify we are inside a Git repository
git rev-parse --is-inside-work-tree >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Current directory is not inside a Git repository.
    exit /b 1
)

REM Move to repository root so relative file paths are always valid
for /f "usebackq delims=" %%R in (`git rev-parse --show-toplevel`) do set "REPO_ROOT=%%R"
pushd "%REPO_ROOT%" >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Failed to switch to repository root: %REPO_ROOT%
    exit /b 1
)

REM Handle optional branch switch/create
if not "%BRANCH_NAME%"=="" (
    git show-ref --verify --quiet "refs/heads/%BRANCH_NAME%"
    if errorlevel 1 (
        echo [BRANCH] Creating and switching to new branch: %BRANCH_NAME%
        if not "%DRY_RUN%"=="1" (
            git checkout -b "%BRANCH_NAME%"
            if errorlevel 1 (
                echo [ERROR] Failed to create branch "%BRANCH_NAME%".
                popd >nul
                exit /b 1
            )
        )
    ) else (
        echo [BRANCH] Switching to existing branch: %BRANCH_NAME%
        if not "%DRY_RUN%"=="1" (
            git checkout "%BRANCH_NAME%"
            if errorlevel 1 (
                echo [ERROR] Failed to switch to branch "%BRANCH_NAME%".
                popd >nul
                exit /b 1
            )
        )
    )
)

REM Prompt/generate tag name if not supplied
if "%TAG_NAME%"=="" (
    for /f "usebackq delims=" %%T in (`powershell -NoProfile -Command "Get-Date -Format 'yyyyMMdd-HHmmss'"`) do set "NOW_STAMP=%%T"
    set "TAG_NAME=auto-%NOW_STAMP%"
)

for /f "usebackq delims=" %%B in (`git rev-parse --abbrev-ref HEAD`) do set "CURRENT_BRANCH=%%B"

echo.
echo ============================================================================
echo  Repo   : %REPO_ROOT%
echo  Branch : %CURRENT_BRANCH%
echo  Prefix : %COMMIT_PREFIX%
echo  Tag    : %TAG_NAME%
if "%DRY_RUN%"=="1" echo  Mode   : DRY RUN (no commits or tags will be written)
echo ============================================================================
echo.

set /a COMMIT_COUNT=0
set /a FAIL_COUNT=0

REM Temp list file to avoid iterator issues while mutating git index
set "TMP_LIST=%TEMP%\triadlink_git_files_%RANDOM%.txt"
if exist "%TMP_LIST%" del /f /q "%TMP_LIST%" >nul 2>&1

REM 1. Already staged files (one per commit)
git diff --cached --name-only > "%TMP_LIST%" 2>nul
for /f "usebackq delims=" %%F in ("%TMP_LIST%") do (
    call :CommitOne "%%F" "staged"
)

REM 2. Tracked modified/deleted unstaged files (one per commit)
git diff --name-only > "%TMP_LIST%" 2>nul
for /f "usebackq delims=" %%F in ("%TMP_LIST%") do (
    call :CommitOne "%%F" "modified"
)

REM 3. Untracked files (including every individual file inside folders!)
git ls-files --others --exclude-standard > "%TMP_LIST%" 2>nul
for /f "usebackq delims=" %%F in ("%TMP_LIST%") do (
    call :CommitOne "%%F" "add"
)

if exist "%TMP_LIST%" del /f /q "%TMP_LIST%" >nul 2>&1

echo.
echo [SUMMARY] Individual file commits created: %COMMIT_COUNT%
if %FAIL_COUNT% GTR 0 (
    echo [WARNING] Commits failed: %FAIL_COUNT%
)

REM Check if repository has at least one commit before tagging
git rev-parse --verify HEAD >nul 2>&1
if errorlevel 1 (
    echo [ERROR] No commits exist yet; skipping tag creation.
    popd >nul
    exit /b 1
)

REM Create annotated git tag
git rev-parse --verify "refs/tags/%TAG_NAME%" >nul 2>&1
if not errorlevel 1 (
    echo [SKIP] Tag "%TAG_NAME%" already exists.
) else (
    echo [TAG] Creating annotated tag "%TAG_NAME%" on %CURRENT_BRANCH%...
    if not "%DRY_RUN%"=="1" (
        git tag -a "%TAG_NAME%" -m "%COMMIT_PREFIX%: %TAG_NAME% (%COMMIT_COUNT% per-file commits on %CURRENT_BRANCH%)"
        if errorlevel 1 (
            echo [ERROR] Failed to create tag "%TAG_NAME%".
            popd >nul
            exit /b 1
        )
        echo [OK] Tag "%TAG_NAME%" created successfully.
    )
)

popd >nul
exit /b 0

:CommitOne
set "FILE_PATH=%~1"
set "ACTION=%~2"
if "%FILE_PATH%"=="" exit /b 0

if "%ACTION%"=="add" (
    set "MSG=%COMMIT_PREFIX%: add %FILE_PATH%"
) else (
    set "MSG=%COMMIT_PREFIX%: update %FILE_PATH%"
)

if "%DRY_RUN%"=="1" (
    echo [DRY-RUN] git commit --only -m "%MSG%" -- "%FILE_PATH%"
    set /a COMMIT_COUNT+=1
    exit /b 0
)

if "%ACTION%"=="modified" (
    if exist "%FILE_PATH%" (
        git add -- "%FILE_PATH%" >nul 2>&1
    ) else (
        git rm --cached -- "%FILE_PATH%" >nul 2>&1
        set "MSG=%COMMIT_PREFIX%: remove %FILE_PATH%"
    )
)

if "%ACTION%"=="add" (
    git add -- "%FILE_PATH%" >nul 2>&1
)

REM Skip if nothing actually changed for this path (e.g., already committed from staged pass)
git diff --cached --quiet -- "%FILE_PATH%" >nul 2>&1
if not errorlevel 1 exit /b 0

echo [COMMIT] %MSG%
git commit --only -m "%MSG%" -- "%FILE_PATH%" >nul
if errorlevel 1 (
    echo [FAIL] Could not commit "%FILE_PATH%".
    set /a FAIL_COUNT+=1
    exit /b 1
)

set /a COMMIT_COUNT+=1
exit /b 0
