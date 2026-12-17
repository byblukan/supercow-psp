#ifndef SC_TIPS_H
#define SC_TIPS_H
#include <string.h>

/* Tablet tips are generated from the user's original txt/ru/tips.txt by
   tools/build_tips.py during the build (port/sc_tips_data.h is ignored by
   git).  The fallback keeps standalone host tools compiling. */
#if defined(__has_include)
# if __has_include("sc_tips_data.h")
#  include "sc_tips_data.h"
# else
static inline const char *sc_tablet_text(const char *key) { return key; }
# endif
#else
# include "sc_tips_data.h"
#endif
#endif
