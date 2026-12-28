#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// What the sync server holds of this card's page turns: one mark for the overall count and one per book.
//
// Every CrossPoint reader of an account uploads under one device id, and the server keeps the highest number it
// was sent. An upload is therefore the server's number plus the pages this card has not sent yet: with the
// card's own count alone, a second reader or a new card would stay below the server's number and not count.
//
// One file per account: another account got none of what this one was sent.
class PageUploads {
 public:
  // The key of the overall count; a book has its BookStats::getPagesId().
  static constexpr uint32_t OVERALL = 0;
  // 16 bytes each. When full, the mark unused for longest goes.
  static constexpr size_t MAX_MARKS = 400;

  // Reads the account's file; a missing or damaged one is empty. False on a card error or without memory: then
  // upload no new pages, since those already sent are unknown. room: how many keys prepare() may add.
  bool load(uint32_t accountKey, size_t room);
  bool save() const;

  // Something of `own`, this card's count now, is not known to be on the server.
  bool pending(uint32_t key, uint32_t own) const;
  // The last upload got no answer. Until the next one settles it, no other count may go to the same number: the
  // server's would rise either way.
  bool unanswered(uint32_t key) const;
  // Works out the number to upload from the server's current one. Save before uploading: an upload whose answer
  // gets lost is then recognised by the server's number, not sent again on top of itself.
  void prepare(uint32_t key, uint32_t own, uint32_t server);
  // The number to upload: the last one prepared, 0 before any (the server keeps its own).
  uint32_t total(uint32_t key) const;
  // The server answered that it has the number.
  void confirm(uint32_t key);
  // After the uploads: every number prepared since load() that was neither confirmed nor is in `unanswered` never
  // reached the server. Its pages count as new again, whatever the server's number is by then.
  void withdrawExcept(const uint32_t* unanswered, size_t count);
  // Something was confirmed or withdrawn since load().
  bool changed() const { return dirty; }

 private:
  struct Mark {
    uint32_t key;
    uint32_t sent;   // this card's pages the server is known to hold
    uint32_t tried;  // this card's pages in the last upload; differs from `sent` until that is confirmed
    uint32_t total;  // the number that upload carried
  };
  static_assert(sizeof(Mark) == 16, "written to the card as it is");

  std::vector<Mark> marks;
  uint32_t account = 0;
  size_t prepared = 0;  // of the marks at the end, how many prepare() put there
  bool dirty = false;

  Mark* find(uint32_t key);
  const Mark* find(uint32_t key) const { return const_cast<PageUploads*>(this)->find(key); }
};
