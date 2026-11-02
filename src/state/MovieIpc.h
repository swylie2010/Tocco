#pragma once
/* F77 fixed-size local IPC: one request and one 960x540 RGB frame, never a queue. */
#include <cstdint>
namespace MusiqueBox {
constexpr int movieIpcTextSize=65536;
constexpr int movieIpcPixelSize=960*540*4;
struct MovieIpc {
    char request[movieIpcTextSize];
    char response[movieIpcTextSize];
    int width,height;
    double timestamp,duration;
    unsigned char pixels[movieIpcPixelSize];
};
}
