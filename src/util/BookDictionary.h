#pragma once

#include <DictIndex.h>

#include <cstring>

#include "DictionaryInstaller.h"

// Selects the converted dictionary a book reads: its language's folder, or the Mandarin one for a
// Cantonese book without its own. With `recover`, first ends an install that a power loss cut short
// in either folder, which lists the folder on the card.
inline void selectBookDictionary(const char* folder, const bool recover) {
  if (recover) {
    bool changed = dictinstall::recoverInterrupted(folder);
    if (std::strcmp(folder, "yue") == 0) changed |= dictinstall::recoverInterrupted("zh");
    if (changed) DictIndex::releaseCaches();
  }
  DictIndex::setLanguageFolder(DictIndex::installedFolderFor(folder));
}
