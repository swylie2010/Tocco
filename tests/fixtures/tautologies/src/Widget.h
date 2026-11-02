// Fixture production code for the tautology sweep. Never compiled.
#pragma once
#include <string>
#include <vector>

struct Widget {
    int width{0};
    std::string shape{"round"};
    bool ready{false};
    std::vector<int> parts;
};

class ResizeWidgetCommand {
public:
    void execute(Widget& w) { w.width = 10; }
};

class ReshapeWidgetCommand {
public:
    void execute(Widget& w) { w.shape = "square"; }
};

inline double lookupBpm(double) { return 90.0; }
inline bool matchBpm(double a, double b) { return a == b; }
inline bool isLoud(const Widget& w) { return w.width > 5; }
