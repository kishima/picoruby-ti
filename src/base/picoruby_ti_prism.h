#ifndef PICORUBY_TI_PRISM_H
#define PICORUBY_TI_PRISM_H

/*
 * Prism 2 glue for the engine's sources.
 *
 * Prism 2 made the parser opaque and moved the parser struct, the constant
 * pool and the arena behind prism/internal/. The engine reads the parser's
 * constant pool and line offsets and keeps the parser on the stack, as the
 * mruby compiler that hosts it does (mruby-compiler includes the same
 * internal headers), so it includes them here. The public headers of the
 * engine (include/) keep to <prism.h>.
 *
 * Locations are a byte offset from the start of the source and a length
 * (they were two pointers); an absent optional location is {0, 0}.
 */
#include <prism.h>
#include <prism/internal/arena.h>
#include <prism/internal/constant_pool.h>
#include <prism/internal/line_offset_list.h>
#include <prism/internal/parser.h>

/* The first and one past the last byte of a location, as pointers into the
   source it was parsed from. */
#define TI_LOC_START(source, loc) ((const uint8_t *)(source) + (loc).start)
#define TI_LOC_END(source, loc) \
  ((const uint8_t *)(source) + (loc).start + (loc).length)
/* Whether an optional location is there. */
#define TI_LOC_PRESENT(loc) ((loc).length != 0)

#endif
