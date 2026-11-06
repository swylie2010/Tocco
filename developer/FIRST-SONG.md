# Your first song, with or without an AI

Tocco is young; if anything breaks, please [tell us](https://github.com/swylie2010/Tocco/issues). As with any
music software, keep your own copies of recordings and song folders that matter to you. Autosave, recovery and
Undo help, but they are not backups.

## Install and remove

Download [Tocco-Setup.exe](https://github.com/swylie2010/Tocco/releases/latest/download/Tocco-Setup.exe), open it
and click **Install**. When it finishes, Tocco opens; from then on it is in your Start menu. Windows may first say
**"Windows protected your PC"** because Tocco is new and not yet signed: click **More info**, then **Run anyway**.

To remove Tocco, use **Settings > Apps > Installed apps > Tocco > Uninstall**. Close Tocco first. Uninstalling
removes the program only: your songs, recordings and settings stay where they are. Save songs in Documents or
another folder of your own.

Installing a newer Tocco replaces the older one; there is nothing to remove first. If an older test copy called
"Tocco Preview" is on the PC, the installer removes it too (Windows asks once for permission, because that copy
was installed for all users).

The portable ZIP is an alternative for people who do not want to install anything: extract the whole archive and
open Tocco.exe. It does not appear in Installed apps; to remove it, move your songs out of its folder and delete
the folder.

## Record, collaborate, export

1. Open Tocco, choose your input and output in **Options > Audio Settings**, and save a new song in Documents.
   Add an audio track, select your microphone input and arm it. Use headphones when monitoring. Press **R** to
   record and again to stop; play back the take and save.
2. To work with an AI, choose **Options > Connect an AI...**, tick the AI apps on your PC and press **Connect**.
   Then start a new chat or session in that app; it can now see and change the song open in Tocco. Tocco does not
   include an AI account or chat service. For ChatGPT, use its Codex mode: ordinary ChatGPT chats can only reach
   tools on the internet, not programs on your PC.
3. Ask the AI to look at the current song, keep your vocal, and propose accompaniment on separate tracks. Listen
   before keeping anything. The melody proposal tools let you compare Original and Option, then Keep or Undo;
   other edits are ordinary Undo steps. Save versions as you work.
4. Choose **File > Finish Song...** to export a stereo WAV and, if wanted, separate stems for the same range.
   Listen to the exported files outside Tocco before sharing them. Tocco does not upload anywhere by itself.

## For an AI app Tocco does not list

Every AI app that supports local MCP servers can start Tocco's connector, `tocco-mcp.exe`, which is installed
beside Tocco (normally `%LOCALAPPDATA%\Programs\Tocco\tocco-mcp.exe`). That includes apps that run free local
models. A model running by itself cannot use Tocco; it needs an app around it that supports MCP. **Options >
Connect an AI...** already lists LM Studio, AnythingLLM and Qwen Code. For any other app, the same window gives
three ways in:

- **Choose its settings file...** adds the app to the list, so Connect and Disconnect work as for any other row.
  Tocco accepts only a JSON file that already has an MCP server list, or an empty one, and changes nothing until you
  press Connect. Disconnecting an app you added also takes it off the list.
- **Copy Tocco's location** is for an app with a form for adding a server: paste it as the command, no arguments.
- **Copy the setup text** copies the entry to paste, which looks like this:

```json
{
  "mcpServers": {
    "tocco": {
      "command": "C:\\Users\\you\\AppData\\Local\\Programs\\Tocco\\tocco-mcp.exe",
      "args": []
    }
  }
}
```

For an AI with less memory, set `"args": ["--tools", "smaller"]`. Tocco then lists 50 tools instead of all of them, and the
AI can reach the rest through `find_tools`. Every tool still works by name.

The connector answers at once, even while Tocco is closed, and opens Tocco itself the first time the AI needs the
song. To check the whole connection, run `tocco-mcp.exe --check`: it prints each step in plain words. The
connector talks to the open window through `%APPDATA%\Tocco\ipc`; never share that folder or its token in a bug report.

## Known limits and feedback

Hardware and plugin compatibility are still limited. Some plugins requesting a restart are quarantined; sends from
buses are not supported. Movie reference audio can be included in an exported mix unless you mute or remove its
track. Human listening and broad device testing remain incomplete. See [capabilities](CAPABILITIES.md) for details.

Please [report bugs](https://github.com/swylie2010/Tocco/issues) with the version, Windows version, audio device,
steps to reproduce, and what you expected versus what happened. A small disposable example is ideal. Do not post
private recordings, credentials or personal information.
