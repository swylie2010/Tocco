/* FIXTURE, not compiled. The same conversion as forge_scalar_conversion.cpp,
   spread over three lines. A line-by-line check sees a bpm on one line and a 60
   on another and refuses neither. */

namespace MusiqueBox {

double regionSeconds(const ProjectState& project, const Region& region) {
    double seconds = region.lengthBeats
                   * 60.0
                   / project.bpm;
    return seconds;
}

} // namespace MusiqueBox
