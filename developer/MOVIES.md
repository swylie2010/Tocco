# Reference movies (F77)

The Windows route uses Media Foundation provided by Windows: MP4 with H.264 video
and optional AAC audio. No third-party encoder binary is downloaded, installed or
redistributed. Windows editions without Media Foundation, or without its H.264/AAC
components, report a codec error. Such installations are not qualified by this route.

One local movie is admitted per song. Movie sources and delivery destinations must
be on local drives; UNC shares and mapped network drives are refused before parent
file operations. Current admission limits are 32 GiB, six hours,
and 3840 by 2160 pixels. Presentation timestamps select frames, including variable
frame rate inputs; the nominal frame-rate field is informational. Decoding belongs
on the movie worker, never the audio callback or message thread. Two decoded frames
are cached. All native codecs run in the packaged ToccoMovieWorker.exe helper, owned in a
kill-on-close Windows job, with a 512 MiB process-memory cap and one-process limit.
Probe/open/hash requests have a 30-second deadline, frame requests five seconds,
and export/extraction five minutes. Deadline or cancellation terminates the child.
A fixed shared-memory buffer carries one request and one preview frame (at most
960x540); there are no unbounded pipes or frame queues. Full-resolution source
video is retained in exports. Only the parent commits a completed staged output.

The movie offset is seconds on the project audio clock, independent of musical tempo:
movie time = project seconds - offset. Before and after the reference movie, the
viewer is blank. The exported soundtrack starts at movie time zero, has the movie's
exact duration, and trims longer tails or pads missing song audio with silence.
Positive movie offsets crop that many seconds from the song's rendered beginning.
Negative offsets pad the beginning. Export choices are Replace original audio or Mix
original audio. Mixed peaks are clipped to full scale; this is not loudness mastering.

Aligned WAV output is stereo, 48 kHz, 24-bit PCM. New MP4 copies retain the compressed
H.264 video and encode the selected soundtrack to stereo AAC at 192 kbps. Source
movies are never overwritten. A source read lease denies concurrent modification
through export; the SHA-256 identity is checked again before replacing a destination.
Output is staged beside the destination and atomically replaced only after success.
Cancellation, decoder errors and failed writes leave the previous destination intact.

AAC framing can make an MP4 container report a slightly longer duration than its
video or aligned PCM soundtrack. The original two-second qualification fixtures
reported 2.005313 seconds externally; their decoded click peaks remained at the
literal requested sample times. This encoder padding is separate from musical tails.

Tests generate original, numbered 24/25/30 fps films with a flash at one second,
and a genuinely variable-timestamp film. A literal PCM impulse tests offset alignment;
the MP4 delivery is reopened to test its AAC track, extraction and mix policy. These
are automated service checks, not evidence of visible playback synchronization or
external-player acceptance. Those observations must be recorded separately.
