// Volume leveller: brings quiet and loud parts closer together. No Windows calls.
#pragma once
#include <memory>

class Leveller {
public:
    Leveller();
    ~Leveller();
    void reset();                             // forget the sound heard so far
    void process(float* stereo, int frames);  // in place, at 44.1 kHz
private:
    struct State;
    std::unique_ptr<State> me;
};
