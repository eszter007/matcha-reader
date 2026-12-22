#pragma once

// What depends on files on the card, brought up to date after a change. Used by the web server, WebDAV and
// the file browser.
namespace filechanges {

// A new or replaced file is complete at `path`. An EPUB, text or Markdown book keeps its reading position.
void written(const char* path);
// A file or folder was renamed or moved.
void moved(const char* from, const char* to);

}  // namespace filechanges
