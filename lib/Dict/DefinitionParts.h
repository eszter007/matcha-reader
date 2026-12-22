#pragma once

// How the parts of one definition text are joined. Written by the dictionary lookups, cut again by
// the word lookup's pages.

// Between two entries.
#define DEFINITION_ENTRY_SEPARATOR "\n\n---\n"
// Opens an entry for another headword the same text can be (分かつ after 分かる), with that headword
// on the rest of the line.
#define DEFINITION_ALTERNATIVE_ARROW "\xe2\x86\x92 "  // →
// Opens the grammar entry's own line: "— Grammar: <pattern> —".
#define DEFINITION_GRAMMAR_HEADING "\xe2\x80\x94 Grammar: "
// Opens a kanji page's line: "— Kanji: <character> —".
#define DEFINITION_KANJI_HEADING "\xe2\x80\x94 Kanji: "
