#include "picoruby_ti_suggest.h"
#include "picoruby_ti_prism.h"
#include "picoruby_ti_arena.h"
#include "picoruby_ti_builtin.h"
#include "picoruby_ti_context.h"
#include "picoruby_ti_define_info.h"
#include "picoruby_ti_eval.h"
#include "picoruby_ti_name.h"
#include "picoruby_ti_t.h"
#include "picoruby_ti_type.h"
#include <stddef.h>
#include <string.h>

typedef struct {
  size_t expected_end;  /* byte offset in the source */
  const pm_node_t *target;
  size_t target_length;
} SuggestTargetSearch;

typedef struct {
  size_t cursor;  /* byte offset in the source */
  const pm_class_node_t *target;
  size_t target_length;
} EnclosingClassSearch;

static int
is_identifier_byte(uint8_t byte) {
  return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
         (byte >= '0' && byte <= '9') || byte == '_' || byte == '!' ||
         byte == '?';
}

static int
find_suggest_prefix(
  const TiContext *context,
  int cursor_byte_offset,
  size_t *dot_offset,
  const uint8_t **prefix,
  size_t *prefix_length,
  int *has_receiver,
  int *is_scope
) {

  size_t cursor = (size_t)cursor_byte_offset;
  size_t start = cursor;

  while (start > 0 && is_identifier_byte(context->source[start - 1]))
    start--;

  *has_receiver = start > 0 && context->source[start - 1] == '.';
  *is_scope = 0;
  *dot_offset = start;

  if (*has_receiver) {
    *dot_offset = start - 1;
  } else if (
    start > 1 &&
    context->source[start - 1] == ':' &&
    context->source[start - 2] == ':'
  ) {
    /* "Klass::PREF" -- scope resolution. The receiver expression ends
       where the two colons begin. */
    *has_receiver = 1;
    *is_scope = 1;
    *dot_offset = start - 2;
  }

  *prefix = context->source + start;
  *prefix_length = cursor - start;

  return 1;
}

static bool
find_enclosing_class_on_visit_descend(const pm_node_t *node, void *data) {
  EnclosingClassSearch *search = data;

  if (PM_NODE_TYPE(node) != PM_CLASS_NODE)
    return true;

  size_t node_end = (size_t)node->location.start + node->location.length;
  if (node->location.start > search->cursor || node_end < search->cursor) {

    return true;
  }

  size_t length = node->location.length;
  if (!search->target || length < search->target_length) {
    search->target = (const pm_class_node_t *)node;
    search->target_length = length;
  }

  return true;
}

/* Prism 2 visitors answer where the walk goes next; this one answers whether
   to descend into the node's children. */
static pm_visit_result_t
find_enclosing_class_on_visit(const pm_node_t *node, void *data) {
  return find_enclosing_class_on_visit_descend(node, data) ? PM_VISIT_DESCEND : PM_VISIT_SKIP;
}

/* Track the class enclosing the cursor so receiverless lookups, an explicit
   `self` receiver, and declared instance variables all resolve against it.
   Shared with hover. */
void
ti_set_enclosing_class_at_cursor(
  TiContext *context,
  const pm_node_t *root,
  int cursor_byte_offset
) {

  EnclosingClassSearch class_search = {
    .cursor = (size_t)cursor_byte_offset,
    .target = NULL,
    .target_length = 0,
  };

  pm_visit_node(root, find_enclosing_class_on_visit, &class_search);

  if (!class_search.target)
    return;

  uint16_t enclosing_class_name_id;

  if (
    !ti_convert_constant_id(
      context,
      class_search.target->name,
      &enclosing_class_name_id
    )
  ) {

    return;
  }

  context->current_class_name_id = enclosing_class_name_id;
  context->current_class_id =
    ti_get_defined_class_id(enclosing_class_name_id);
}

static bool
find_suggest_target_on_visit_descend(const pm_node_t *node, void *data) {
  SuggestTargetSearch *search = data;

  if ((size_t)node->location.start + node->location.length != search->expected_end)
    return true;

  size_t length = node->location.length;

  if (!search->target || length < search->target_length) {
    search->target = node;
    search->target_length = length;
  }

  return true;
}

/* Prism 2 visitors answer where the walk goes next; this one answers whether
   to descend into the node's children. */
static pm_visit_result_t
find_suggest_target_on_visit(const pm_node_t *node, void *data) {
  return find_suggest_target_on_visit_descend(node, data) ? PM_VISIT_DESCEND : PM_VISIT_SKIP;
}

static int
matches_prefix(
  const uint8_t *name,
  size_t name_length,
  const uint8_t *prefix,
  size_t prefix_length
) {
  return name_length >= prefix_length &&
         memcmp(name, prefix, prefix_length) == 0;
}

static int
has_suggestion(
  const TiSuggestionList *out,
  const char *contents,
  const char *detail
) {

  for (int index = 0; index < out->count; index++) {
    const TiSuggestion *suggestion = &out->items[index];

    if (strcmp(suggestion->contents, contents) == 0 &&
        strcmp(suggestion->detail, detail) == 0) {
      return 1;
    }
  }

  return 0;
}

static void
append_builtin_suggestions(
  uint8_t class_id,
  int use_static_methods,
  int show_class_name,
  const uint8_t *prefix,
  size_t prefix_length,
  int max_additions,
  TiSuggestionList *out
) {

  const TiBuiltinMethod *methods[TI_SUGGESTION_CAPACITY];
  int initial_count = out->count;
  if (out->count >= TI_SUGGESTION_CAPACITY)
    return;

  int method_count =
    ti_collect_builtin_methods_matching_partial_method_name(
      class_id,
      use_static_methods,
      prefix,
      prefix_length,
      methods,
      TI_SUGGESTION_CAPACITY
    );

  for (int index = 0; index < method_count; index++) {
    const TiBuiltinMethod *method = methods[index];
    const char *name = ti_get_builtin_method_name(method);
    const char *signature = ti_get_builtin_signature(method);

    if (has_suggestion(out, name, signature))
      continue;

    if (out->count >= TI_SUGGESTION_CAPACITY ||
        out->count - initial_count >= max_additions)
      return;

    TiSuggestion *suggestion = &out->items[out->count++];
    suggestion->detail = signature;
    suggestion->document = ti_get_builtin_document(method);
    suggestion->contents = name;
    suggestion->contents_length = (int)strlen(name);

    suggestion->class_name = NULL;

    if (show_class_name)
      suggestion->class_name = ti_get_builtin_class_name(class_id);
  }
}

static void
append_builtin_constant_suggestions(
  uint8_t class_id,
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  const TiBuiltinConstant *constants[TI_SUGGESTION_CAPACITY];

  int constant_count =
    ti_collect_builtin_constants_matching_prefix(
      class_id,
      prefix,
      prefix_length,
      constants,
      TI_SUGGESTION_CAPACITY
    );

  for (int index = 0; index < constant_count; index++) {
    const TiBuiltinConstant *constant = constants[index];
    const char *name = ti_get_builtin_constant_name(constant);
    const char *signature = ti_get_builtin_constant_signature(constant);

    if (has_suggestion(out, name, signature))
      continue;

    if (out->count >= TI_SUGGESTION_CAPACITY)
      return;

    TiSuggestion *suggestion = &out->items[out->count++];
    suggestion->detail = signature;
    suggestion->document = ti_get_builtin_constant_document(constant);
    suggestion->contents = name;
    suggestion->contents_length = (int)strlen(name);
    suggestion->class_name = NULL;
  }
}

static char *
copy_name_to_arena(const TiName *name) {
  const uint8_t *bytes = ti_get_name_bytes(name);

  if (!bytes)
    return NULL;

  char *copy = ti_allocate_from_arena((size_t)name->byte_length + 1);
  if (!copy)
    return NULL;

  memcpy(copy, bytes, name->byte_length);
  copy[name->byte_length] = '\0';

  return copy;
}

static void
append_class_suggestion(
  const char *class_name,
  size_t class_name_length,
  TiSuggestionList *out
) {

  if (has_suggestion(out, class_name, class_name))
    return;

  TiSuggestion *suggestion = &out->items[out->count++];
  suggestion->detail = class_name;
  suggestion->document = "";
  suggestion->contents = class_name;
  suggestion->contents_length = (int)class_name_length;
  suggestion->class_name = NULL;
}

static void
append_builtin_class_suggestions(
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  for (
    uint8_t class_id = 1;
    class_id < ti_builtin_class_count &&
    out->count < TI_SUGGESTION_CAPACITY;
    class_id++
  ) {

    const char *class_name = ti_get_builtin_class_name(class_id);
    size_t class_name_length = strlen(class_name);

    if (!matches_prefix(
          (const uint8_t *)class_name,
          class_name_length,
          prefix,
          prefix_length
        )) {

      continue;
    }

    append_class_suggestion(class_name, class_name_length, out);
  }
}

/* "Outer::PREF" offers the database classes nested directly in Outer
   ("Outer::Inner" -> "Inner"). The names point into the database, no copy. */
static void
append_nested_class_suggestions(
  uint8_t outer_class_id,
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  const char *outer_name = ti_get_builtin_class_name(outer_class_id);

  if (!outer_name)
    return;

  size_t outer_length = strlen(outer_name);

  for (
    uint8_t class_id = 1;
    class_id < ti_builtin_class_count &&
    out->count < TI_SUGGESTION_CAPACITY;
    class_id++
  ) {

    const char *class_name = ti_get_builtin_class_name(class_id);

    if (
      strncmp(class_name, outer_name, outer_length) != 0 ||
      class_name[outer_length] != ':' ||
      class_name[outer_length + 1] != ':'
    ) {

      continue;
    }

    const char *inner_name = class_name + outer_length + 2;

    if (strstr(inner_name, "::"))
      continue;

    size_t inner_length = strlen(inner_name);

    if (!matches_prefix(
          (const uint8_t *)inner_name,
          inner_length,
          prefix,
          prefix_length
        )) {

      continue;
    }

    if (has_suggestion(out, inner_name, class_name))
      continue;

    TiSuggestion *suggestion = &out->items[out->count++];
    suggestion->detail = class_name;
    suggestion->document = "";
    suggestion->contents = inner_name;
    suggestion->contents_length = (int)inner_length;
    suggestion->class_name = NULL;
  }
}

static void
append_defined_class_suggestions(
  TiContext *context,
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  for (
    int index = 0;
    index < ti_get_define_info_count() && out->count < TI_SUGGESTION_CAPACITY;
    index++
  ) {

    TiDefineInfo *define_info = ti_get_define_info(index);

    if (!define_info || !define_info->is_class)
      continue;

    const TiName *name = ti_get_name(define_info->name_id);
    const uint8_t *name_bytes = ti_get_name_bytes(name);

    if (
      !name_bytes ||
      !matches_prefix(name_bytes, name->byte_length, prefix, prefix_length)
    ) {
      continue;
    }

    char *contents = copy_name_to_arena(name);

    if (!contents) {
      context->failed = 1;
      return;
    }

    append_class_suggestion(contents, name->byte_length, out);
  }
}

static char *
make_signature_content(
  const TiDefineInfo *define_info,
  const TiName *name
) {

  char return_type[TI_TYPE_STRING_CAPACITY];

  size_t return_type_length =
    (size_t)ti_type_to_string(
      define_info->return_t_node_index,
      return_type,
      sizeof(return_type)
    );

  if (return_type_length == 0) {
    memcpy(return_type, "untyped", sizeof("untyped"));
    return_type_length = sizeof("untyped") - 1;
  }

  size_t length = name->byte_length + 2;

  for (int index = 0; index < define_info->define_arg_count; index++) {
    const TiName *define_arg =
      ti_get_name(define_info->define_arg_name_ids[index]);

    if (define_arg)
      length += define_arg->byte_length;

    if (index > 0)
      length += 2;
  }

  length += sizeof(" -> ") - 1 + return_type_length;

  char *detail = ti_allocate_from_arena(length + 1);
  if (!detail)
    return NULL;

  const uint8_t *name_bytes = ti_get_name_bytes(name);
  if (!name_bytes)
    return NULL;

  size_t offset = 0;
  memcpy(detail + offset, name_bytes, name->byte_length);
  offset += name->byte_length;
  detail[offset++] = '(';

  for (int index = 0; index < define_info->define_arg_count; index++) {
    const TiName *define_arg =
      ti_get_name(define_info->define_arg_name_ids[index]);

    if (index > 0) {
      detail[offset++] = ',';
      detail[offset++] = ' ';
    }

    if (define_arg) {
      const uint8_t *define_arg_bytes = ti_get_name_bytes(define_arg);

      if (!define_arg_bytes)
        return NULL;

      memcpy(detail + offset, define_arg_bytes, define_arg->byte_length);
      offset += define_arg->byte_length;
    }
  }

  detail[offset++] = ')';
  memcpy(detail + offset, " -> ", sizeof(" -> ") - 1);
  offset += sizeof(" -> ") - 1;
  memcpy(detail + offset, return_type, return_type_length);
  offset += return_type_length;
  detail[offset] = '\0';

  return detail;
}

static void
append_define_info_suggestions_for_owner(
  TiContext *context,
  uint16_t class_name_id,
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  for (int index = 0;
       index < ti_get_define_info_count() &&
       out->count < TI_SUGGESTION_CAPACITY;
       index++) {

    TiDefineInfo *define_info = ti_get_define_info(index);

    if (
      !define_info ||
      define_info->is_class ||
      define_info->owner_class_name_id != class_name_id
    ) {

      continue;
    }

    const TiName *name = ti_get_name(define_info->name_id);
    const uint8_t *name_bytes = ti_get_name_bytes(name);

    if (
      !name_bytes ||
      !matches_prefix(name_bytes, name->byte_length, prefix, prefix_length)
    ) {
      continue;
    }

    char *contents = copy_name_to_arena(name);
    char *detail = make_signature_content(define_info, name);

    if (!contents || !detail) {
      context->failed = 1;
      return;
    }

    if (has_suggestion(out, contents, detail))
      continue;

    TiSuggestion *suggestion = &out->items[out->count++];
    suggestion->detail = detail;
    suggestion->document = "";
    suggestion->contents = contents;
    suggestion->contents_length = (int)name->byte_length;
    suggestion->class_name = NULL;
  }
}

static void
append_define_info_suggestions(
  TiContext *context,
  uint8_t class_id,
  const uint8_t *prefix,
  size_t prefix_length,
  TiSuggestionList *out
) {

  uint8_t lookup_class_id = class_id;

  for (int chain_depth = 0;
       chain_depth < TI_SUPERCLASS_CHAIN_LIMIT &&
       lookup_class_id != TI_CLASS_NONE;
       chain_depth++) {

    if (lookup_class_id < TI_CLASS_USER_BASE) {
      append_builtin_suggestions(
        lookup_class_id,
        0,
        0,
        prefix,
        prefix_length,
        TI_SUGGESTION_CAPACITY,
        out
      );

      return;
    }

    const TiDefineInfo *class_define_info =
      ti_get_class_define_info(lookup_class_id);

    if (!class_define_info)
      return;

    append_define_info_suggestions_for_owner(
      context,
      class_define_info->name_id,
      prefix,
      prefix_length,
      out
    );

    lookup_class_id = ti_resolve_superclass_id(lookup_class_id);
  }
}

int
ti_collect_suggestions_at_cursor(
  TiContext *context,
  const pm_node_t *root,
  int cursor_byte_offset,
  TiSuggestionList *out
) {

  size_t dot_offset;
  const uint8_t *prefix;
  size_t prefix_length;
  int has_receiver;
  int is_scope;

  if (!find_suggest_prefix(
        context,
        cursor_byte_offset,
        &dot_offset,
        &prefix,
        &prefix_length,
        &has_receiver,
        &is_scope
      )) {

    return 0;
  }

  ti_set_enclosing_class_at_cursor(context, root, cursor_byte_offset);

  if (!has_receiver) {
    if (prefix_length > 0 && prefix[0] >= 'A' && prefix[0] <= 'Z') {
      append_builtin_class_suggestions(prefix, prefix_length, out);
      append_defined_class_suggestions(context, prefix, prefix_length, out);
    }

    append_define_info_suggestions_for_owner(
      context,
      0,
      prefix,
      prefix_length,
      out
    );

    if (context->current_class_id != TI_CLASS_NONE) {
      append_define_info_suggestions(
        context,
        context->current_class_id,
        prefix,
        prefix_length,
        out
      );
    }

    append_builtin_suggestions(
      TI_CLASS_OBJECT,
      0,
      0,
      prefix,
      prefix_length,
      TI_SUGGESTION_CAPACITY,
      out
    );

    append_builtin_suggestions(
      TI_CLASS_KERNEL,
      0,
      0,
      prefix,
      prefix_length,
      TI_SUGGESTION_CAPACITY,
      out
    );

    return out->count;
  }

  SuggestTargetSearch search = {
    .expected_end = (size_t)dot_offset,
    .target = NULL,
    .target_length = 0,
  };

  pm_visit_node(root, find_suggest_target_on_visit, &search);

  if (!search.target)
    return 0;

  uint16_t target_t_node_index = ti_eval_expression(context, search.target, 0);
  const T *target_t = ti_get_t(target_t_node_index);

  if (!target_t)
    return 0;

  int show_class_name = target_t->union_next != 0;
  int target_count = 0;
  const T *counted_target_t = target_t;

  while (counted_target_t) {
    target_count++;
    counted_target_t = ti_get_t(counted_target_t->union_next);
  }

  int max_additions = TI_SUGGESTION_CAPACITY / target_count;

  while (target_t) {
    if ((target_t->t_flags & TI_T_FLAG_DEFINED_CLASS) != 0) {
      if (!show_class_name && (target_t->t_flags & TI_T_FLAG_STATIC) == 0) {
        append_define_info_suggestions(
          context,
          target_t->object_class_id,
          prefix,
          prefix_length,
          out
        );
      }
    } else if (target_t->object_class_id != TI_CLASS_UNTYPED) {
      int is_static_target = (target_t->t_flags & TI_T_FLAG_STATIC) != 0;

      /* "Klass::" offers the class constants first, then the static
         methods (:: can invoke those too). "Klass." stays methods-only. */
      if (is_scope && is_static_target) {
        append_builtin_constant_suggestions(
          target_t->object_class_id,
          prefix,
          prefix_length,
          out
        );
      }

      append_builtin_suggestions(
        target_t->object_class_id,
        is_static_target,
        show_class_name,
        prefix,
        prefix_length,
        max_additions,
        out
      );

      /* The nested classes come last, so they never push out a candidate
         offered before. */
      if (is_scope && is_static_target) {
        append_nested_class_suggestions(
          target_t->object_class_id,
          prefix,
          prefix_length,
          out
        );
      }
    }

    target_t = ti_get_t(target_t->union_next);
  }

  return out->count;
}

int
ti_fill_suggestions_at_cursor(
  const TiSourceList *sources,
  int cursor_byte_offset,
  TiSuggestionList *out
) {

  if (out)
    memset(out, 0, sizeof(*out));

  if (
    !sources || !sources->items || sources->count <= 0 || !out
  ) {
    return 0;
  }

  const TiSource *source = &sources->items[sources->count - 1];
  const char *source_bytes = "";

  if (source->source)
    source_bytes = source->source;

  if (
    (!source->source && source->source_byte_length > 0) ||
    cursor_byte_offset < 0 ||
    cursor_byte_offset > source->source_byte_length ||
    !ti_evaluate_sources(sources, NULL)
  ) {

    return 0;
  }

  /* Prism 2: the tree lives in an arena, given back in one piece. */
  pm_arena_t arena = { 0 };
  pm_parser_t parser;

  pm_parser_init(
    &arena,
    &parser,
    (const uint8_t *)source_bytes,
    (size_t)source->source_byte_length,
    NULL
  );

  pm_node_t *root = pm_parse(&parser);

  if (!root) {
    pm_parser_cleanup(&parser);
    pm_arena_cleanup(&arena);
    return 0;
  }

  TiContext context = {
    .parser = &parser,
    .source = (const uint8_t *)source_bytes,
    .source_length = (size_t)source->source_byte_length,
  };

  if (!ti_did_arena_overflow()) {
    ti_collect_suggestions_at_cursor(&context, root, cursor_byte_offset, out);
  }

  pm_parser_cleanup(&parser);
  pm_arena_cleanup(&arena);

  if (context.failed || ti_did_arena_overflow()) {
    memset(out, 0, sizeof(*out));
    return 0;
  }

  return out->count;
}
