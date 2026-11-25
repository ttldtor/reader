// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#ifndef READER_XHTML_ENTITIES_H
#define READER_XHTML_ENTITIES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read-only pinned Lexbor trie lookup. name excludes '&' and ';'.
 * Returns static UTF-8 data and its length, or NULL for an unknown complete name.
 * The caller retains its input; this helper allocates nothing and performs no I/O.
 */
const char *readerXhtmlEntity(const char *name, size_t length, size_t *value_length);

#ifdef __cplusplus
}
#endif
#endif
