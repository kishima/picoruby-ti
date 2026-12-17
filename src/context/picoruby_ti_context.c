#include "picoruby_ti_context.h"
#include "picoruby_ti_prism.h"
#include "picoruby_ti_name.h"

int
ti_convert_constant_id(
  TiContext *context,
  pm_constant_id_t constant_id,
  uint16_t *name_id
) {

  if (!context)
    return 0;

  if (!ti_intern_constant(context->parser, constant_id, name_id)) {
    context->failed = 1;
    return 0;
  }

  return 1;
}

const pm_constant_t *
ti_get_constant(const TiContext *context, pm_constant_id_t constant_id) {
  if (!context || !context->parser || constant_id == 0)
    return NULL;

  return pm_constant_pool_id_to_constant(
    &context->parser->constant_pool,
    constant_id
  );
}

/* The parser already holds where every line starts, so the row is a binary
   search over those offsets rather than a count of the newlines from the
   start of the source, which grew with the document on every definition. */
uint16_t
ti_calculate_row(const TiContext *context, const uint8_t *location) {

  size_t offset = 0;

  if (location > context->source)
    offset = (size_t)(location - context->source);

  if (offset > context->source_length)
    offset = context->source_length;

  int32_t row = pm_line_offset_list_line(
    &context->parser->line_offsets,
    (uint32_t)offset,
    1
  );

  if (row < 1)
    return 1;

  if (row > UINT16_MAX)
    return UINT16_MAX;

  return (uint16_t)row;
}
