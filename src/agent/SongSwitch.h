#pragma once
/**
 * F53 (song-switch parity): what is owed to the song being left, whoever replaces it.
 *
 * WHY: New, Open and template each did these steps inline in the window, and the
 * agent's new_project / load_project / new_from_template did some, none or a
 * different subset -- so a song an agent left kept its pending jobs, its
 * proposals and its audition, and (new_project) its audio in the engine. One
 * function, called from every door, so the doors cannot drift apart again.
 *
 * The session number says which OPENING of a song is current. It lives here, not
 * in the window, because headless Tocco has no window and the agent's doors must
 * bump it too. Jobs carry it; a result from an earlier opening is never applied.
 */
#include <cstdint>
#include <string>

namespace MusiqueBox {

class AudioEngine;

/** Which opening of a song is current. Starts at 1; every switch adds one. Message thread. */
uint64_t currentSongSession();

/**
 * Leaves the current song: cancels its pending jobs (the queue's and the guest's),
 * drops its in-memory proposals, stops recording/playback and auditions, resets
 * the transport to zero, and starts a new session. A saved session position may
 * be explicitly restored afterward.
 * Pass the id of the song being left (it may already have been replaced in
 * memory). Message thread (headless: the server's thread).
 */
void retireSongBeingLeft(const std::string& leavingProjectId, AudioEngine& engine, const std::string& reason);

} // namespace MusiqueBox
