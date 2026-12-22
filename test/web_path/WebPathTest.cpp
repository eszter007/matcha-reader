#include <gtest/gtest.h>

#include "network/WebPath.h"

TEST(WebPathTest, APlusInAUrlIsAPlus) {
  EXPECT_EQ(webpath::fromUrl("/b/C++%20a.epub"), "/b/C++ a.epub");
  EXPECT_EQ(webpath::fromUrl("/b/C%2B%2b%20a.epub"), "/b/C++ a.epub");
}

TEST(WebPathTest, EveryNameSurvivesTheWayThereAndBack) {
  for (const char* path :
       {"/b/C++ a.epub", "/100% #1?&.epub", "/日本/漫画 1.epub", "/a'b(c)=d;e@f,g.txt", "/%2B.epub"}) {
    EXPECT_EQ(webpath::fromUrl(webpath::percentEncode(path).c_str()), path);
  }
  EXPECT_EQ(webpath::percentEncode("/a b/C++.epub"), "/a%20b/C%2B%2B.epub");
}

TEST(WebPathTest, DecodesOnlyCompleteEscapes) {
  EXPECT_EQ(webpath::fromUrl("/100%"), "/100%");
  EXPECT_EQ(webpath::fromUrl("/%4"), "/%4");
  EXPECT_EQ(webpath::fromUrl("/%zz%41"), "/%zzA");
}

TEST(WebPathTest, TakesThePathOfAFullUrl) {
  EXPECT_EQ(webpath::fromUrl("http://matcha.local/Books/a.epub"), "/Books/a.epub");
  EXPECT_EQ(webpath::fromUrl("http://matcha.local:80/Books/"), "/Books");
  EXPECT_EQ(webpath::fromUrl("http://matcha.local"), "/");
  EXPECT_EQ(webpath::fromUrl("/"), "/");
}

TEST(WebPathTest, AnAbsolutePathHasNoDetours) {
  EXPECT_EQ(webpath::absolute(""), "/");
  EXPECT_EQ(webpath::absolute("Books//./x/../a.epub/"), "/Books/a.epub");
  EXPECT_EQ(webpath::absolute("/../../a"), "/a");
  EXPECT_EQ(webpath::fromUrl("/Books/%2e%2e/%2Ecrosspoint/x"), "/.crosspoint/x");
  EXPECT_EQ(webpath::fromUrl("/a%00b"), "/a");
}

TEST(WebPathTest, BookkeepingFoldersAreProtectedHoweverTheyAreSpelled) {
  for (const char* path :
       {"/System Volume Information", "/System Volume Information/x.txt", "/a/XTCache/b", "/xtcache",
        "/system volume information. ", "/ System Volume Information", "System Volume Information"}) {
    EXPECT_TRUE(webpath::isProtected(path, false)) << path;
    EXPECT_TRUE(webpath::isProtected(path, true)) << path;
  }
  for (const char* path : {"", "/", "/Books/a.epub", "/System Volume", "/XTCache2", "/System Volume Information 2"}) {
    EXPECT_FALSE(webpath::isProtected(path, false)) << path;
    EXPECT_FALSE(webpath::isProtected(path, true)) << path;
  }
}

TEST(WebPathTest, DotNamesAreProtectedOnlyForWebDav) {
  for (const char* path : {"/.Trashes", "/a/ .hidden/b.epub", ".fonts"}) {
    EXPECT_FALSE(webpath::isProtected(path, false)) << path;
    EXPECT_TRUE(webpath::isProtected(path, true)) << path;
  }
}
