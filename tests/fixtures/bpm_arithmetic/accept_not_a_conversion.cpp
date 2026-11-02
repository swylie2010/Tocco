/* FIXTURE, not compiled. Three BPMs beside a sixty, none of them a conversion:
   a floor, a ceiling and a comparison. Nothing here converts musical time into
   clock time, so nothing here needs the map -- and none of it is on any
   allowlist, which is the point. A gate that refused these would be paid for in
   exemptions that mean nothing, and a list of meaningless exemptions is where a
   real one goes to hide. */

namespace MusiqueBox {

double sanitiseBpm(double proposedBpm) {
    if (proposedBpm < 60.0) {
        proposedBpm = 60.0;
    }
    return std::clamp(proposedBpm * 1.05, 60.0, 180.0);
}

} // namespace MusiqueBox
