// The tag editor's dialog. What happens with what was typed is in tag_box.cpp too, as members of App.
#pragma once
#include "shell.h"
#include "tag_write.h"

// Shows the six fields of `typed`, which is `was` unless a save of it failed; `strict_year`: the file takes only a
// year of four digits. true: Save was pressed and `now` differs from `was`, in the fields that were changed and in no
// other. false also if the owner went away.
bool tag_box(HWND owner, HINSTANCE, const Str& name, const TagFields& was, const TagFields& typed, bool strict_year, TagFields& now);
