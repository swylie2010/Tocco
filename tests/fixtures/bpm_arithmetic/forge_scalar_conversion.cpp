/* FIXTURE, not compiled. The plain shape tools/check_bpm_arithmetic.py exists to
   refuse: a region length converted from beats to seconds at one tempo. */

namespace MusiqueBox {

double regionSeconds(const ProjectState& project, const Region& region) {
    return region.lengthBeats * 60.0 / project.bpm;
}

} // namespace MusiqueBox
