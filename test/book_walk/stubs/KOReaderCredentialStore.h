#pragma once

#include <cstdint>

enum class DocumentMatchMethod : uint8_t { FILENAME = 0, BINARY = 1 };

struct FakeCredentialStore {
  DocumentMatchMethod getMatchMethod() const { return DocumentMatchMethod::FILENAME; }
};
inline FakeCredentialStore fakeCredentialStore;
#define KOREADER_STORE fakeCredentialStore
