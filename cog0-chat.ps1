<#
.SYNOPSIS
    Launch the native zero-Python C++ cog-zero conversational chat shell.
.DESCRIPTION
    Delegates cleanly to cog0-chat.sh inside WSL Ubuntu-24.04, building the
    standalone Release (-O3) cog0 binary if needed and launching `cog0 --chat`.
.EXAMPLE
    .\cog0-chat.ps1
    .\cog0-chat.ps1 --persona ghost
    .\cog0-chat.ps1 --monitor 8080
#>
param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ExtraArgs
)

$ErrorActionPreference = 'Stop'
& wsl.exe -d Ubuntu-24.04 -- /mnt/o/cog-zero/cog0-chat.sh @ExtraArgs
exit $LASTEXITCODE
