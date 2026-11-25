// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "xhtml_entities.h"
#include <lexbor/core/sbst.h>
#define LXB_HTML_TOKENIZER_RES_ENTITIES_SBST
#include <lexbor/html/tokenizer/res.h>

const char *readerXhtmlEntity(const char *name, size_t length, size_t *value_length) {
  const lexbor_sbst_entry_static_t *table = lxb_html_tokenizer_res_entities_sbst;
  const lexbor_sbst_entry_static_t *root = &table[1];
  const lexbor_sbst_entry_static_t *entry = NULL;
  size_t index;

  *value_length = 0;

  for (index = 0; index < length; ++index) {
    entry = lexbor_sbst_entry_static_find(table, root, (lxb_char_t)name[index]);

    if (entry == NULL) {
      return NULL;
    }

    root = &table[entry->next];
  }

  entry = lexbor_sbst_entry_static_find(table, root, ';');

  if (entry == NULL || entry->value == NULL) {
    return NULL;
  }

  *value_length = entry->value_len;

  return (const char *)entry->value;
}
