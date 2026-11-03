# Tocco experimental preview

**This is a test version. It may crash, behave unexpectedly, or lose or damage your music. Do not keep your only copy of a recording or project in Tocco.**

Try it with disposable projects or copies. Keep separate backups of original recordings and complete song folders, including their media. Autosave, recovery and Undo are useful but are not substitutes for backups. Save a separate copy before letting an AI make changes. Project compatibility may change between preview versions.

## Install and remove

Open [Windows downloads](https://github.com/swylie2010/Tocco/releases/tag/untagged-83a653cc3994cc8b4f02), then download **Tocco-Windows-Install.zip**. Right-click the ZIP and choose **Extract All**. Open **Tocco > INSTALL > START HERE** and press **Push to begin installation**. The bundle contains the installer and offline sound library. During private review, the owner must sign in to see the draft download.

To remove Tocco, open that same window and press **Uninstall Tocco**, or search the Windows Start menu for **Uninstall Tocco**. If you downloaded GitHub's source ZIP instead, its **INSTALL > START HERE** window helps you get the Windows Setup download; no compiler is required.

The Windows setup executable installs Tocco Preview and registers it under **Settings > Apps > Installed apps**. Choose **Tocco Preview (experimental) > Uninstall** to remove application files and shortcuts. Close Tocco first. Windows may ask for administrator permission.

Uninstall leaves your songs, recordings and per-user settings/recovery data alone. Save songs in Documents or another folder you own, outside the installation directory. Back up your music before an upgrade or uninstall.

The ZIP is an optional portable edition: extract the whole archive and open Tocco.exe. It does not register in Installed apps. To remove an older ZIP copy, close Tocco, move any songs and recordings out of that folder, then delete only the extracted application folder. Installing the new setup does not convert or remove an old ZIP copy.

## Record, collaborate, export

1. Open Tocco, choose your input/output in **Options > Audio Settings**, and save a new song in Documents. Add an audio track, select your microphone input and arm it. Use headphones when monitoring. Press **R** to record and again to stop; play back the take and save.
2. Back up the song and its media. For AI collaboration, use an external assistant that supports local MCP tools and install Python 3. Tocco does not include an AI account or chat service. Configure the assistant to run `python` with the installed `mcp_gui_bridge.py` as its argument. Keep Tocco's window open: the bridge connects to that same project.
3. Ask the assistant to inspect the current song, preserve your vocal, and propose accompaniment on separate tracks. Audition the result before keeping it. The melody proposal tools support comparing Original and Option, Keep and Undo; other edits do not all use that proposal workflow. Review changes and save versions as you work.
4. Choose **File > Finish Song…** to export a stereo WAV and, if wanted, separate stems for the same song range. Listen to the exported files outside Tocco before sharing them. You can upload the resulting audio yourself to a service that accepts audio uploads; Tocco has no automatic Suno upload or polishing integration. Check the service's current upload options and limits.

Example MCP configuration (replace the script path with your actual installation):

```json
{
  "mcpServers": {
    "tocco": {
      "command": "python",
      "args": ["C:\\Program Files\\Tocco Preview\\mcp_gui_bridge.py"]
    }
  }
}
```

The bridge uses `%APPDATA%\Tocco\ipc` by default. For a custom profile, pass `--ipc-dir` followed by its IPC folder. Never share the IPC token or include that folder in a bug report.

## Known limits and feedback

Hardware and plugin compatibility are still limited. Some plugins requesting a restart are quarantined; sends from buses are not supported. Movie reference audio can be included in an exported mix unless you mute or remove its track. Human listening and broad device testing remain incomplete. See [capabilities](CAPABILITIES.md) for details.

Please [report bugs](https://github.com/swylie2010/Tocco/issues) with the version, Windows version, audio device, steps to reproduce, and what you expected versus what happened. A small disposable example is ideal. Do not post private recordings, credentials or personal information. A preview is an invitation to test and give feedback, not a promise that your work is safe.
