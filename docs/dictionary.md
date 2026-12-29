# Dictionary

Look up words and phrases while reading an EPUB using an offline StarDict dictionary stored on the SD card.

Japanese and Chinese books do not use StarDict: they read converted files from `/dictionaries/jp/` (Japanese),
`/dictionaries/zh/` (Mandarin, simplified and traditional) and `/dictionaries/yue/` (Cantonese), because their text
has no word spaces and the lookup segments the page by dictionary word.
See [dictionary-setup.md](dictionary-setup.md) for the files and converter commands; everything below is about the other languages.

## Supported Format

The reader supports **StarDict** dictionaries. When searching for dictionaries online, look for "StarDict format" or files with `.dict`, `.idx`, and `.ifo` extensions.

A dictionary folder must contain:

- `.idx` — word index (required, **must be uncompressed** — a `.idx.gz` will not work; decompress it on your computer with `gzip -d` first)
- `.dict` or `.dict.dz` — definition data (`.dict.dz` is supported as-is; entries are decompressed on the fly during lookup)
- `.syn` — synonym index (optional; maps alternate spellings and irregular forms to their headword)
- `.ifo` — metadata (optional)

Not supported: dictionaries with 64-bit index offsets (`idxoffsetbits=64` in the `.ifo` — rare, and rejected with an error).

> [!NOTE]  
> If you use .dict.dz and Crosspoint failed to load your dictionary with error message "Not enough memory", try unzipping it.

## Setting Up a Dictionary

1. Copy your dictionary folder(s) to `/dictionaries/` on the SD card — one dictionary per folder, e.g. `/dictionaries/webster/webster.idx` + `webster.dict.dz`. A hidden `/.dictionaries/` folder (dot-prefixed) works the same way, for keeping it out of the file browser.
2. Open **Settings → Reader → Dictionary Settings → Fallback for other languages** on the device.
3. Select the dictionary to use when a book's language has no matching dictionary, or **None** to disable fallback lookups. For a tagged EPUB with matching language folders, those dictionaries are used automatically: up to four in one language (`/dictionaries/en/collins/`, `/dictionaries/en/wiktionary/`) are all checked, and every entry found is shown in one run of pages, with the dictionary picked here first if it is one of them and the rest by folder name. The **Dictionary** row in a book's **Reader Settings → Dictionary Settings** shows the dictionary a book reads first and is read-only.

The Fallback for other languages row only appears when at least one usable dictionary folder exists. Folders containing more than one dictionary (multiple `.idx` stems) are skipped as ambiguous.

## Looking Up Words and Phrases

Three ways to start a lookup while reading:

- **Long-press a word on the screen** (touch devices). The definition opens straight away, with no setting to turn
  on first. A press that lands between words opens ordinary word selection instead, so the gesture is never a dead
  end. Closing a definition opened this way returns to the page.
- Open the reader menu (**Confirm**) and choose **Look Up**.
- Or set **Settings → Controls → Front buttons → Menu long press** to "Dictionary", then hold **Confirm** (~0.4s) on the reading page.

### Selecting Text

**On button-driven devices:**

1. A selection cursor appears on a word. **Press** any direction button to move to the next or previous word; at the end of a line it carries on into the next line. **Hold** a button (about 0.7 s) to jump a whole line.
2. Press **Confirm** (**Look Up**) to look up the highlighted word.
3. Press **Back** at any time to cancel and return to reading.

In the definition, a press scrolls one screen and carries on to the next entry at the end; a hold skips straight to the next or previous entry.

**On touchscreen devices:**

- Tap or drag the selection handles across words to highlight a word or phrase, then tap **Look Up**.

On the very first lookup with a dictionary (and again whenever the `.idx` or `.syn` source file changes), the reader shows *"Indexing dictionary…"* while it builds small sidecar files next to them — a `.qidx` for the word index, and a `.sidx` when a `.syn` synonym file is present. Each sidecar is rebuilt independently, only when its own source changes. This takes a few seconds for large dictionaries and makes all subsequent lookups fast. The sidecars can be deleted safely at any time — they will simply be rebuilt.

### How Lookup Works

1. **Direct match** — the word or phrase is searched as-is (case-insensitive) in the dictionary index. Leading and trailing punctuation and whitespace are stripped automatically. Hebrew niqqud and cantillation marks are removed from the search term so pointed text can match unpointed headwords. Basic Arabic vowel marks (U+064B–U+0650, U+0652) and superscript alef (U+0670) are also removed; shaddah, hamza, and maddah remain significant. Multi-word phrases match dictionary entries containing spaces (such as idioms, phrasal verbs, or compound terms).
2. **Synonyms** — on a miss, if the dictionary ships a `.syn` file, alternate spellings and irregular forms recorded there are resolved to their headword (e.g. `oxen` → `ox`, `colour` → `color`). When one form belongs to several headwords (`went` → `go` and `wend`, よんで → 読む and 呼ぶ), each headword's entry is shown, in dictionary order, as its own page of the panel. This step is skipped if the `.sidx` sidecar could not be built (e.g. transient low memory during indexing); the dictionary otherwise stays usable, and the build is retried the next time it is opened.
3. **Inflection** — still no match: word forms are retried automatically, using the rules for the book's language.
   - Accented capitals are folded first, in every language, so a word at the start of a sentence (`École`, `Être`, `Über`) reaches its lowercase headword.
   - **English**, and any language without its own rules: possessives and plurals (`dogs` → `dog`, `stories` → `story`) and verb endings (`walked` → `walk`, `running` → `run`, `making` → `make`).
   - **French**: elision (`l'eau` → `eau`, `qu'il` → `il`), plurals and feminines (`journaux` → `journal`, `heureuse` → `heureux`, `nouvelle` → `nouveau`), the three regular conjugations across their tenses (`parlaient` → `parler`, `mangeons` → `manger`, `finissent` → `finir`, `vendu` → `vendre`), the stem-alternating families built on them (`éteignit` → `éteindre`, `connaissons` → `connaître`, `conduisit` → `conduire`), and adjective → adverb (`lentement` → `lent`).
4. **Not found** — a short popup appears and you return to word selection.

The rules are selected by the book's language tag, falling back to the language folder the dictionary sits in (`/dictionaries/fr/...`) for a book with no tag. They cover regular morphology only: irregular verbs that share no stem with their lemma (French `est`, `ont`, `fut`, `vais`), and a verb's irregular passé simple (French `connus`, `naquit`), are not rule-reachable and need a `.syn`, which resolves them in one step and works in any language.

## Vocabulary History

With **Reader Settings → Save Vocabulary Lookups** on, every successful lookup is appended to `/vocabulary.jsonl` at the root of the SD card: StarDict lookups, Japanese and Chinese book lookups, manga lookups, and lookups made inside a definition. It is separate from sentence mining and from `My Clippings.txt`. Failed lookups are not recorded, and an SD-card write failure does not interrupt the dictionary.

The file uses UTF-8 **JSON Lines**: one JSON object per line, versioned with `"v":1`, in the same layout as CrossPoint's vocabulary history. Each record has a random `id`, `word` (the word as the page shows it), `headword` (dictionary match), `definition` (plain text), and `timestamp` (Unix seconds, or `null` when the clock is unavailable). It also includes `title`, `author`, `series`, `series_index`, `chapter`, `page` (1-based chapter page), `spine` (0-based EPUB spine index), and `start_offset` (always `null`: the lookup screens do not track the word's source offset). `chapter` is the TOC entry of the spine item being read. Manga records leave `chapter` empty and `page` and `spine` at 0. A lookup made inside a definition records the book of the lookup it was opened from. Definitions are limited to 2 KiB, words and headwords to 160 UTF-8 bytes each, and book fields to bounded lengths; `definition_truncated` says whether the definition was shortened.

One record is written per looked-up word: stepping to the next word or a selection that brings in more words adds a record for each word. Repeated lookups are recorded separately.

## The Definition Screen

When a word is found, the definition screen shows the matched headword at the top and the definition text below, with a page counter for long definitions.

HTML dictionaries (`sametypesequence=h`) and XDXF dictionaries (`sametypesequence=x`) use the EPUB text-layout engine for supported formatting such as headings, bold, italics, lists, and line breaks. Unrecognized tags keep their text without special formatting. Images and stylesheets are ignored. When **Reader Settings → Text Settings → Alignment** is **Justify** (the default) or **Book's Style**, these definitions are aligned to the left. **Left**, **Center** and **Right** apply as set. If an entry has a list of senses, each sense after the first starts on a new page. If an entry in these dictionaries has no markup at all, each numbered or lettered sense (`1.`, `2.`, `a)`, `b)`) starts on a new line, with its number or letter in bold. In `1. a)`, the letter stays on the same line as the number. Definitions that are too large or cannot be parsed or laid out within the available memory fall back to plain text.

A dictionary whose `.ifo` has no `sametypesequence` stores the type in each entry field. HTML (`h`) and XDXF (`x`) fields use the same formatting support, text fields are shown as text, and binary fields such as images and sounds are skipped. An entry with only empty or binary fields counts as not found.

A readable `.ifo` file with a missing or empty `sametypesequence` enables the type stored in each entry field. HTML (`h`) and XDXF (`x`) fields use the same formatting support. Text fields are shown as text; binary fields, such as images and sounds, are skipped. Missing, empty, or unreadable `.ifo` files retain plain-text handling.

Inline entries with only empty or binary fields are skipped. If all matching entries are empty, the lookup reports no match.

Definitions are drawn in your reading font. Dictionaries may use IPA symbols (e.g. `ˈ ː ɹ ɪ ʊ`…) as pronunciation guide, which built-in reader fonts do not include, so they are shown as `�`. To see them, install an [SD card font](./sd-card-fonts.md) that covers IPA and select it as the reading font.

- **Left/Right** or side **Up/Down** — previous / next page
- **Back** — return to word selection
- **Touch** — the card pages the same way the reader itself is set to turn pages (**Settings → Controls → Taps
  and gestures**): with the **Previous Page** and **Next Page** tap zones, with swipes, or not at all when **Touch
  Reader Controls** is off. A tap outside the card puts it away.
- **Long press on a word** (touch), or **hold Confirm** and pick a word with the page buttons — look that word up in
  the same dictionaries. Its entry opens over this one; **Back** returns here, **hold Back** returns to the book.
  In an entry opened this way a short **Confirm** starts the cursor too. Up to 8 entries can be open at once; on the
  X4 and X3, which have less memory, one entry over the first.



## Where to find dictionaries

> credit to https://github.com/koreader/koreader/wiki/Dictionary-support for the list.

- The [reader.dict](https://www.reader-dict.com) (ex "BoboTiG/ebook-reader-dict") project provides StarDict version of daily dumps of [Wiktionary](https://www.wiktionary.org/) monolingual dictionaries for a variety of languages. It also provides [non-free multilingual](https://www.reader-dict.com) dictionaries.
- The [WikDict](https://www.wikdict.com) project provides free bilingual dictionaries based on [Wiktionary](https://www.wiktionary.org/) for a lot of language pairs. StarDict versions can be [downloaded from here](https://download.wikdict.com/dictionaries/stardict/).
- The [`Vuizur/Wiktionary-Dictionaries`](https://github.com/Vuizur/Wiktionary-Dictionaries) repository contains dictionaries based on [Wiktionary](https://www.wiktionary.org/) from many languages to English, including English-English.
- The [DictInfo](https://www.dictinfo.com/) website provides outdated monolingual dictionaries based on [Wiktionary](https://www.wiktionary.org/).
- The [Firedict site](https://tuxor1337.frama.io/firedict/dictionaries.html) contains a list of freely available dictionaries.
- [wiktionary_stardict](https://xxyzz.github.io/wiktionary_stardict/): update monthly.
- [Fictionaries](https://fictionary.gumroad.com/) provides dictionaries for various speculative fiction books and series.
- [World Factbooks Archive](https://github.com/MilkMp/CIA-World-Factbooks-Archive-1990-2025) provides 36 years of CIA's World Factbook dictionaries in StarDict format.
- [StarDict-Hebrew](https://github.com/Uri-Tauber/StarDict-Hebrew) Hebrew-English StarDict versions of Babylon dictionaries.
