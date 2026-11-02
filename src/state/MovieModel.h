#pragma once
/* F77: durable reference-movie metadata. Offsets are seconds on the audio clock. */
#include <string>
namespace MusiqueBox {
struct MovieReference {
    std::string path, identity;
    double durationSeconds{0}, offsetSeconds{0}, frameRate{0};
    int width{0}, height{0};
    bool hasAudio{false};
    bool usesPresentationTimestamps{true};
};
}
