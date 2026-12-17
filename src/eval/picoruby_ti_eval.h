#ifndef PICORUBY_TI_EVAL_H
#define PICORUBY_TI_EVAL_H

#include "picoruby_ti_context.h"
#include "picoruby_ti_prism.h"
#include "picoruby_ti_source.h"
#include <stdint.h>

#define TI_EVAL_DEPTH_LIMIT 8

/*
 * One parsed source, kept so that the walks of a request share it.
 *
 * A request walks its document three times: the two evaluation rounds, then
 * the walk at the cursor. None of the walks changes the tree or the parser
 * (they only read nodes and the constant pool), so one parse serves all three.
 * Only one tree is held at a time: parsing another source gives the held one
 * back first, so the most memory in use is still one tree, as when every walk
 * parsed its own.
 *
 * Zero-initialize, then ti_parse_tree; ti_release_tree when done.
 */
typedef struct TiTree {
  pm_arena_t arena;
  pm_parser_t parser;
  pm_node_t *root;
  const TiSource *source;
} TiTree;

int ti_parse_tree(TiTree *tree, const TiSource *source);
void ti_release_tree(TiTree *tree);

int ti_evaluate_sources(
  const TiSourceList *sources,
  TiDiagnosticList *diagnostics
);
/* ti_evaluate_sources that leaves the last parsed tree in `tree` (the last
   source's, when it succeeds), for the walk at the cursor to reuse. The
   caller releases it whatever the result. */
int ti_evaluate_sources_keeping_tree(
  const TiSourceList *sources,
  TiDiagnosticList *diagnostics,
  TiTree *tree
);
uint16_t ti_eval_statements(
  TiContext *context,
  const pm_statements_node_t *statements,
  int depth
);
uint16_t
ti_eval_expression(TiContext *context, const pm_node_t *node, int depth);
void ti_eval_node(TiContext *context, const pm_node_t *node);

#endif
