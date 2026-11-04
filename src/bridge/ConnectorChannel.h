#pragma once
/*
 * ConnectorChannel.h -- how tocco-mcp.exe talks to a running Tocco window.
 *
 * HOW THE PIECES FIT
 *   An AI app (Claude, Codex, Cursor ...) starts tocco-mcp.exe and speaks MCP to it over
 *   stdin/stdout. The Tocco window never sees that pipe. Instead the window watches a folder
 *   in the user's Tocco data area (%APPDATA%\Tocco\ipc, or TOCCO_APP_DATA_ROOT\ipc) and
 *   answers request files left there. This class is the go-between for ONE connection:
 *
 *     ipc/token            written by the window; every request must carry it
 *     ipc/gui_alive.json   the window's heartbeat, rewritten about once a second
 *     ipc/conn/<id>/       THIS connection's own folder (R32 bug 5): request.json goes in,
 *                          response.json comes back. Two AI apps get two folders, so they
 *                          can no longer overwrite or swallow each other's messages, which is
 *                          what made two Claude sessions time out on 2026-11-03.
 *
 *   The folder id is random, made only of letters and digits, and the folder is removed when
 *   the connection ends. Nothing here ever deletes anything outside its own folder.
 */

#include <juce_core/juce_core.h>
#include <string>

namespace MusiqueBox {

class ConnectorChannel {
public:
    /** Opens (creates) this connection's own folder under `ipcDir`/conn. No window needed. */
    explicit ConnectorChannel(juce::File ipcDir);
    /** Removes this connection's folder and only that folder. */
    ~ConnectorChannel();

    ConnectorChannel(const ConnectorChannel&) = delete;
    ConnectorChannel& operator=(const ConnectorChannel&) = delete;

    /**
     * Is a Tocco window answering right now? True when its heartbeat is under 5 s old and it
     * has published a token. Output `why`: a plain sentence when false. No side effects.
     */
    bool windowAlive(std::string& why) const;

    /**
     * Send one request and wait for its reply.
     * Inputs: the JSON-RPC request (must have an id); how long to wait.
     * Output: the reply, or a void var with `error` set to a plain sentence.
     * Side effects: writes then removes request/response files in this connection's folder.
     */
    juce::var relay(const juce::var& request, int timeoutMs, std::string& error);

    /** Hand the window a notification (no reply expected). Side effect: one request file. */
    void post(const juce::var& notification);

    const juce::File& folder() const { return mFolder; }
    const juce::File& ipcDir() const { return mIpcDir; }

private:
    bool waitForEmptySlot() const;
    bool writeRequest(const juce::var& message, std::string& error);
    juce::var awaitResponse(const juce::var& id, int timeoutMs, std::string& error);
    juce::String readToken() const;

    juce::File mIpcDir;
    juce::File mFolder;
};

/** A fresh random connection id: 24 letters and digits. */
juce::String makeConnectionId();

} // namespace MusiqueBox
