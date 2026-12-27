#pragma once
#include <stddef.h>

// Caller owns the returned UTF-8 text. Blank lines separate ranked sections.
char *article_text(const char *data, size_t size, const char *question, size_t *characters);
