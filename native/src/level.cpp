// Volume leveller. It passes the sound through unchanged for now.
#include "level.h"

struct Leveller::State {};

Leveller::Leveller() = default;
Leveller::~Leveller() = default;
void Leveller::reset() {}
void Leveller::process(float*, int) {}
