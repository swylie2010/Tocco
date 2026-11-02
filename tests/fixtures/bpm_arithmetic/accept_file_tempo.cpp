/* FIXTURE, not compiled. A conversion on a loop file's OWN tempo, which a tempo
   map cannot improve: the recording has one tempo, and the arithmetic that turns
   its seconds into its beats is scalar because the file is. It is accepted only
   because allowlist_with_reason.txt says so, in writing. */

namespace MusiqueBox {

double loopLengthInBeats(double fileSeconds, double fileBpm) {
    return fileSeconds * fileBpm / 60.0;
}

} // namespace MusiqueBox
