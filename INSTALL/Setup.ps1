# Windows' built-in PowerShell opens a simple front door for installation/removal.
# No downloaded program runs until the user presses Install and its hash matches.
[CmdletBinding()]
param([switch]$CheckOnly, [string]$PreviewPath = '')
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$release = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'release.json') -Raw | ConvertFrom-Json

function Get-ToccoUninstaller {
    # Read only Tocco's own registration; never execute arbitrary registry commands.
    foreach ($key in @('HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview', 'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview', 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview')) {
        if (!(Test-Path -LiteralPath $key)) { continue }
        $entry = Get-ItemProperty -LiteralPath $key
        if ($entry.DisplayName -ne 'Tocco Preview (experimental)') { continue }
        if ($entry.UninstallString -match '^"?(.+\\Uninstall\.exe)"?$') {
            if (Test-Path -LiteralPath $Matches[1] -PathType Leaf) { return $Matches[1] }
        }
    }
    return $null
}

function Test-ToccoInstaller([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw 'The installer file is missing. Choose the Windows Setup download.' }
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $release.sha256) {
        throw 'This file does not match this Tocco preview. Download the matching installation bundle and extract it again. Nothing was installed.'
    }
}

if ($CheckOnly) { return }
[System.Windows.Forms.Application]::EnableVisualStyles()
$form = New-Object System.Windows.Forms.Form
$form.Text = 'Tocco - Install or uninstall'
$form.ClientSize = New-Object System.Drawing.Size(650, 480)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.Font = New-Object System.Drawing.Font('Segoe UI', 11)
$form.BackColor = [System.Drawing.Color]::White

function Add-Label([string]$Text, [int]$Top, [int]$Height) {
    $label = New-Object System.Windows.Forms.Label
    $label.Text = $Text
    $label.SetBounds(30, $Top, 590, $Height)
    $form.Controls.Add($label)
    return $label
}
function Add-Button([string]$Text, [int]$Top) {
    $button = New-Object System.Windows.Forms.Button
    $button.Text = $Text
    $button.SetBounds(30, $Top, 590, 48)
    $form.Controls.Add($button)
    return $button
}
$heading = Add-Label 'Welcome to Tocco' 24 40
$heading.Font = New-Object System.Drawing.Font('Segoe UI', 22, [System.Drawing.FontStyle]::Bold)
$null = Add-Label 'Make music. No programming tools needed.' 72 30
$install = Add-Button 'Push to begin installation' 112
$install.BackColor = [System.Drawing.Color]::FromArgb(26, 100, 70)
$install.ForeColor = [System.Drawing.Color]::White
$install.FlatStyle = 'Flat'
$choose = Add-Button 'Already downloaded? Choose the Setup file...' 172
$remove = Add-Button 'Uninstall Tocco' 232
$status = Add-Label '' 294 80
$null = Add-Label 'Experimental preview. Test with copies and keep backups of your music. Windows may ask permission to install or remove Tocco.' 390 62
$script:installerPath = Join-Path $PSScriptRoot $release.filename

function Update-Status {
    $installed = Get-ToccoUninstaller
    $remove.Enabled = [bool]$installed
    $status.Text = if ($installed) { 'Tocco is installed. Uninstall removes the app and its shortcuts. Your songs and personal settings stay.' }
        elseif (Test-Path -LiteralPath $script:installerPath) { 'Ready to install. Press the green button above.' }
        else { 'Press the green button to download Windows Setup in your browser. Then open the downloaded file to install Tocco.' }
}
function Show-Problem($Problem) {
    [System.Windows.Forms.MessageBox]::Show($Problem, 'Tocco setup', 'OK', 'Warning') | Out-Null
}
$choose.Add_Click({
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = 'Choose the Tocco Windows Setup file you downloaded'
    $dialog.Filter = 'Tocco Windows Setup|*.exe'
    if ($dialog.ShowDialog() -eq 'OK') {
        $script:installerPath = $dialog.FileName
        $status.Text = 'Installer selected. Press Push to begin installation.'
    }
    $dialog.Dispose()
})
$install.Add_Click({
    try {
        if (!(Test-Path -LiteralPath $script:installerPath)) {
            Start-Process $release.download_url
            $status.Text = 'Your browser is downloading Windows Setup. Open the downloaded file to begin installation. Sign in to GitHub if asked during private review.'
            return
        }
        $install.Enabled = $false
        $status.Text = 'Checking your installer. This may take a moment...'
        $form.Refresh()
        Test-ToccoInstaller $script:installerPath
        Start-Process -FilePath $script:installerPath
        $status.Text = 'Setup has opened. Follow its steps, then open Tocco from the Windows Start menu.'
    } catch { Show-Problem $_.Exception.Message }
    finally { $install.Enabled = $true }
})
$remove.Add_Click({
    try {
        $uninstaller = Get-ToccoUninstaller
        if (!$uninstaller) { Update-Status; return }
        Start-Process -FilePath $uninstaller
        $status.Text = 'The uninstall window has opened. Follow its steps to remove Tocco. Your songs and settings stay.'
    } catch { Show-Problem $_.Exception.Message }
})
$form.Add_Activated({ Update-Status })
Update-Status
if ($PreviewPath) {
    $form.Show()
    [System.Windows.Forms.Application]::DoEvents()
    $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
    $form.DrawToBitmap($bitmap, (New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)))
    $bitmap.Save($PreviewPath, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    $form.Close()
    $form.Dispose()
    return
}
[void]$form.ShowDialog()
$form.Dispose()
