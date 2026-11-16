// mote: cparse -E
// #pragma once: the file is read once, whatever path names it.
#include "inc/once.h"
#include "inc/once.h"
#include "inc/../inc/once.h"
#include "./inc/once.h"
#pragma unknown_pragma is ignored
#pragma GCC diagnostic push
after
