#include <Arduino.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <string>

#include "ReaderGrayPass.h"

namespace {
constexpr size_t PLANE = static_cast<size_t>(GfxRenderer::HEIGHT) * GfxRenderer::WIDTH_BYTES;
// Band buffers of this many bytes or more fail; how many more succeed first.
size_t failFrom = SIZE_MAX;
int succeedFirst = 0;
size_t psramBytes = 0;
}  // namespace

uint8_t* allocateBytes(const size_t size) {
  if (size >= failFrom && succeedFirst-- <= 0) return nullptr;
  return new uint8_t[size]();
}

void HalMemory::PsramDeleter::operator()(uint8_t* buffer) const { std::free(buffer); }
HalMemory::PsramBuffer HalMemory::allocatePsram(const size_t bytes) {
  return PsramBuffer(bytes <= psramBytes ? static_cast<uint8_t*>(std::malloc(bytes)) : nullptr);
}

namespace {

class ReaderGrayPassTest : public testing::Test {
 protected:
  void SetUp() override {
    failFrom = SIZE_MAX;
    succeedFirst = 0;
    psramBytes = 0;
    ESP = {};
  }
  void TearDown() override { failFrom = SIZE_MAX; }

  // The calls of one pass; `cancelAt` is the poll that answers yes (1 = the first).
  std::string run(const ReaderGrayPass::Spec& spec, const int cancelAt = 0) {
    renderer.calls.clear();
    int polls = 0;
    const auto draw = [this] { draws++; };
    const auto cancel = [&] { return ++polls == cancelAt; };
    draws = 0;
    pass.run(spec, ReaderGrayPass::Draw(draw), ReaderGrayPass::Cancel(cancel), pagesUntilFullRefresh);
    return renderer.calls;
  }
  std::string runBuffered(const bool refreshRunning, const bool onePass, const int cancelAt = 0) {
    renderer.calls.clear();
    int polls = 0;
    const auto draw = [this] { draws++; };
    const auto cancel = [&] { return ++polls == cancelAt; };
    draws = 0;
    result = pass.runBuffered(refreshRunning, onePass, ReaderGrayPass::Draw(draw), ReaderGrayPass::Cancel(cancel));
    return renderer.calls;
  }

  GfxRenderer renderer;
  ReaderGrayPass pass{renderer};
  ReaderGrayPass::BufferedResult result;
  int draws = 0;
  int pagesUntilFullRefresh = 7;
};

const std::string LSB_BANDS = "L band0+80 band80+80 band160+80 band240+80 band320+80";
const std::string MSB_BANDS = "M band0+80 band80+80 band160+80 band240+80 band320+80";

TEST_F(ReaderGrayPassTest, StreamsBandsAndResyncs) {
  ReaderGrayPass::Spec spec;
  spec.stripRows = 160;
  EXPECT_EQ(run(spec),
            "wait L band0+160 upL0+160 band160+160 upL160+160 band320+80 upL320+80 "
            "M band0+160 upM0+160 band160+160 upM160+160 band320+80 upM320+80 gray B resync");
  EXPECT_EQ(draws, 6);
  EXPECT_EQ(renderer.lastClear, 0x00);
  EXPECT_EQ(pagesUntilFullRefresh, 7);
}

TEST_F(ReaderGrayPassTest, TallBandsFallBackTo80Rows) {
  failFrom = 160 * GfxRenderer::WIDTH_BYTES;
  ReaderGrayPass::Spec spec;
  spec.stripRows = 160;
  run(spec);
  EXPECT_EQ(draws, 10);
}

TEST_F(ReaderGrayPassTest, CancelledPassShowsNothingAndResyncs) {
  ReaderGrayPass::Spec spec;
  EXPECT_EQ(run(spec, 2), "wait L band0+80 upL0+80 B resync");
  // The last look, after all ten bands.
  const std::string calls = run(spec, 11);
  EXPECT_EQ(draws, 10);
  EXPECT_EQ(calls.find("gray"), std::string::npos);
}

TEST_F(ReaderGrayPassTest, WithoutMemoryThePageStaysBw) {
  failFrom = 1;
  ReaderGrayPass::Spec spec;
  EXPECT_EQ(run(spec), "wait");
  spec.resyncIfSkipped = true;
  EXPECT_EQ(run(spec), "wait resync");
  EXPECT_EQ(pagesUntilFullRefresh, 7);
  // An absolute base may not have shown the page, so it is shown as B/W.
  spec.absolute = true;
  EXPECT_EQ(run(spec), "wait B show resync");
  EXPECT_EQ(pagesUntilFullRefresh, 6);
}

TEST_F(ReaderGrayPassTest, WholeFramesParkTheBwPage) {
  ReaderGrayPass::Spec spec;
  spec.strips = false;
  spec.clear = 0xFF;
  EXPECT_EQ(run(spec), "wait park L copyL M copyM gray B unpark");
  EXPECT_EQ(renderer.lastClear, 0xFF);
  EXPECT_EQ(run(spec, 2), "wait park L B unpark");  // after the draw, before the upload
  EXPECT_EQ(draws, 1);
  renderer.parks = false;
  EXPECT_EQ(run(spec), "wait park");
}

TEST_F(ReaderGrayPassTest, TwoInternalBuffersAreDrawnBeforeTheWait) {
  EXPECT_EQ(runBuffered(true, true), LSB_BANDS + " " + MSB_BANDS + " wait upL0+400 upM0+400 gray B resync");
  EXPECT_EQ(result.buffers, 2);
  EXPECT_FALSE(result.cancelled);
}

TEST_F(ReaderGrayPassTest, OneInternalBufferDrawsTheSecondPlaneAfterTheFirstUpload) {
  failFrom = PLANE;
  succeedFirst = 1;
  EXPECT_EQ(runBuffered(true, true), LSB_BANDS + " wait upL0+400 " + MSB_BANDS + " upM0+400 gray B resync");
  EXPECT_EQ(result.buffers, 1);
}

TEST_F(ReaderGrayPassTest, KeepsHeapInReserve) {
  ESP.freeHeap = PLANE + 60000 - 1;
  EXPECT_EQ(runBuffered(true, true), "");
  EXPECT_EQ(result.buffers, 0);
  ESP.freeHeap = PLANE + 60000;
  ESP.maxAlloc = PLANE + 16 * 1024 - 1;
  EXPECT_EQ(runBuffered(true, true), "");
  ESP.maxAlloc++;
  runBuffered(true, true);
  EXPECT_EQ(result.buffers, 2);
}

TEST_F(ReaderGrayPassTest, NoInternalBuffersWithoutARunningRefresh) {
  EXPECT_EQ(runBuffered(false, true), "");
  EXPECT_EQ(result.buffers, 0);
}

TEST_F(ReaderGrayPassTest, BufferedPassCanBeCancelledAtEveryStep) {
  EXPECT_EQ(runBuffered(true, true, 2), "L band0+80 wait B resync");
  EXPECT_TRUE(result.cancelled);
  EXPECT_EQ(runBuffered(true, true, 11), LSB_BANDS + " " + MSB_BANDS + " wait B resync");
  EXPECT_EQ(runBuffered(true, true, 12), LSB_BANDS + " " + MSB_BANDS + " wait upL0+400 B resync");
  EXPECT_EQ(runBuffered(true, true, 13), LSB_BANDS + " " + MSB_BANDS + " wait upL0+400 upM0+400 B resync");
  EXPECT_TRUE(result.cancelled);
}

#ifdef BOARD_HAS_PSRAM
TEST_F(ReaderGrayPassTest, PsramPlanesAreDrawnTogether) {
  psramBytes = 2 * PLANE;
  EXPECT_EQ(runBuffered(false, true), "L pair400 wait upL0+400 upM0+400 gray B resync");
  EXPECT_EQ(draws, 1);
  EXPECT_EQ(result.buffers, 2);
  EXPECT_EQ(runBuffered(false, false), "L band0+400 M band0+400 wait upL0+400 upM0+400 gray B resync");
}

TEST_F(ReaderGrayPassTest, PsramGivesOneBandPerPlane) {
  psramBytes = 2 * PLANE;
  EXPECT_EQ(run({}), "wait L band0+400 upL0+400 M band0+400 upM0+400 gray B resync");
}

// The manga reader's pass from its pixel cache, which can fail to read.
TEST_F(ReaderGrayPassTest, OnePassDrawsOnceBeforeTheWait) {
  psramBytes = 2 * PLANE;
  renderer.calls.clear();
  const auto draw = [this] {
    draws++;
    return true;
  };
  EXPECT_TRUE(pass.showOnePass(CallRef<bool>(draw)));
  EXPECT_EQ(renderer.calls, "L pair400 wait upL0+400 upM0+400 gray B resync");
  EXPECT_EQ(draws, 1);
  EXPECT_EQ(renderer.lastClear, 0x00);
}

TEST_F(ReaderGrayPassTest, OnePassThatCannotDrawLeavesThePanelAlone) {
  psramBytes = 2 * PLANE;
  renderer.calls.clear();
  const auto fails = [] { return false; };
  EXPECT_FALSE(pass.showOnePass(CallRef<bool>(fails)));
  EXPECT_EQ(renderer.calls, "L pair400 B");
}

TEST_F(ReaderGrayPassTest, OnePassWithoutPsramDoesNothing) {
  renderer.calls.clear();
  bool drawn = false;
  const auto draw = [&] { return drawn = true; };
  EXPECT_FALSE(pass.showOnePass(CallRef<bool>(draw)));
  EXPECT_FALSE(drawn);
  EXPECT_EQ(renderer.calls, "");
}

TEST_F(ReaderGrayPassTest, OnePassKeepsItsPlanesForTheNextPage) {
  psramBytes = 2 * PLANE;
  const auto draw = [] { return true; };
  EXPECT_TRUE(pass.showOnePass(CallRef<bool>(draw)));
  psramBytes = 0;  // a second allocation would fail
  EXPECT_TRUE(pass.showOnePass(CallRef<bool>(draw)));
}
#endif

}  // namespace
