#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "util/SenseMarkers.h"

namespace {
std::string lines(const std::string& text) {
  SenseMarkers senses;
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    const SenseMarkers::Marker marker = senses.next(text, i);
    if (marker.startsLine) out += '|';
    if (marker.length > 0) out += '*';
    const size_t length = std::max<size_t>(marker.length, 1);
    out += text.substr(i, length);
    i += length - 1;
  }
  return out;
}
}  // namespace

TEST(SenseMarkers, LettersStartLines) {
  EXPECT_EQ(lines("[Pron.; 2.Pers. Sg.] [ahd. du]: a) Anrede; du Gl.!; b) (ugs.) man: daran."),
            "[Pron.; 2.Pers. Sg.] [ahd. du]: |*a) Anrede; du Gl.!; |*b) (ugs.) man: daran.");
}

TEST(SenseMarkers, LettersStartAgainInEachNumber) {
  EXPECT_EQ(lines("[Adj.]: 1. a) fest; b) stabil. 2. schwer. 3. a) streng; b) scharf."),
            "[Adj.]: |*1. *a) fest; |*b) stabil. |*2. schwer. |*3. *a) streng; |*b) scharf.");
}

TEST(SenseMarkers, FirstSenseAtTheStartNeedsNoLine) { EXPECT_EQ(lines("1. eins; 2. zwei"), "*1. eins; |*2. zwei"); }

TEST(SenseMarkers, ReferencesAndDatesAreNotSenses) {
  for (const char* text :
       {"die: mit Gas (2 a) gespeiste Lampe.", "der: Posten (1 b), der wacht.", "am 1. Mai; am 2. Mai",
        "Inf. u. 2. Part.: Kegelspiele", "Teil: b) ohne a", "x: a)", "x: 1.", "a", ""}) {
    EXPECT_EQ(lines(text), text);
  }
}

TEST(SenseMarkers, MoreThanNineNumbers) {
  std::string text = "x:";
  std::string expected = "x:";
  for (int i = 1; i <= 12; ++i) {
    text += " " + std::to_string(i) + ". s;";
    expected += " |*" + std::to_string(i) + ". s;";
  }
  EXPECT_EQ(lines(text), expected);
}

TEST(SenseMarkers, NumbersBeforeTheFirstSenseAreNotSenses) {
  EXPECT_EQ(lines("Dichter, geb. 1. Mai 1900: 1. eins; 2. zwei"), "Dichter, geb. 1. Mai 1900: |*1. eins; |*2. zwei");
  EXPECT_EQ(lines("ich: [Pron.; 1. Pers. Sg.]: 1. eins; 2. zwei"), "ich: [Pron.; 1. Pers. Sg.]: |*1. eins; |*2. zwei");
}

TEST(SenseMarkers, SquareBracketsNeedNotClose) {
  EXPECT_EQ(lines("die [frz. tasse [ arab. tas]: a) Gefäß; b) Inhalt"),
            "die [frz. tasse [ arab. tas]: |*a) Gefäß; |*b) Inhalt");
}

TEST(SenseMarkers, SensesInRoundBracketsStayInTheLine) {
  EXPECT_EQ(lines("Wendung: keinen W. tun (schweiz.: 1. still sein. 2. ruhen); fest"),
            "Wendung: keinen W. tun (schweiz.: 1. still sein. 2. ruhen); fest");
}
