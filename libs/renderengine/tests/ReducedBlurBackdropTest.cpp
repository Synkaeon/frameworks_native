/*
 * SPDX-FileCopyrightText: Synkaeon
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android-base/properties.h>
#include <common/FlagManager.h>
#include <gtest/gtest.h>
#include <renderengine/ExternalTexture.h>
#include <renderengine/impl/ExternalTexture.h>
#include <ui/GraphicBuffer.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "RenderEngineTestUtils.h"

namespace android::renderengine {
namespace {

constexpr uint32_t kWidth = 256;
constexpr uint32_t kHeight = 512;
constexpr char kReducedProperty[] = "debug.renderengine.reduced_blur_backdrop";
constexpr char kKeepProperty[] = "debug.renderengine.keep_blur_backdrop";

// A picture of what is behind a blur at a reduced size must not be seen in the result. Every test
// draws the same layers with and without it.
class ReducedBlurBackdropTest
      : public ::testing::TestWithParam<
                std::tuple<std::shared_ptr<RenderEngineFactory>, RenderEngine::BlurAlgorithm>> {
protected:
    static void SetUpTestSuite() { FlagManager::getMutableInstance().setUnitTestMode(); }

    void SetUp() override {
        const auto& [factory, algorithm] = GetParam();
        mRE = factory->createRenderEngine(algorithm);
        ASSERT_NE(mRE, nullptr);
        mBuffer = makeBuffer(kWidth, kHeight);
    }

    void TearDown() override {
        base::SetProperty(kReducedProperty, "");
        base::SetProperty(kKeepProperty, "");
        mBuffer = nullptr;
        mRE = nullptr;
    }

    std::shared_ptr<ExternalTexture> makeBuffer(uint32_t width, uint32_t height) {
        constexpr uint64_t kUsage = GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_SW_WRITE_OFTEN |
                GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE;
        return std::make_shared<
                impl::ExternalTexture>(sp<GraphicBuffer>::make(width, height,
                                                               HAL_PIXEL_FORMAT_RGBA_8888, 1u,
                                                               kUsage, "ReducedBlurBackdropTest"),
                                       *mRE,
                                       impl::ExternalTexture::Usage::READABLE |
                                               impl::ExternalTexture::Usage::WRITEABLE);
    }

    static DisplaySettings displaySettings() {
        DisplaySettings display;
        display.namePlusId = "display";
        display.physicalDisplay = Rect(kWidth, kHeight);
        display.clip = Rect(kWidth, kHeight);
        return display;
    }

    static LayerSettings colorLayer(const FloatRect& bounds, half3 color) {
        LayerSettings layer;
        layer.geometry.boundaries = bounds;
        layer.source.solidColor = color;
        layer.alpha = 1.0f;
        layer.uniqueLayerId = 1;
        return layer;
    }

    static LayerSettings blurLayer(int radius) {
        LayerSettings layer;
        layer.name = "blur";
        layer.geometry.boundaries = FloatRect(0, 0, kWidth, kHeight);
        layer.backgroundBlurRadius = radius;
        layer.alpha = 1.0f;
        layer.skipContentDraw = true;
        layer.uniqueLayerId = 2;
        return layer;
    }

    static BlurRegion blurRegion(const Rect& bounds, float corner, uint32_t radius,
                                 int32_t material) {
        return {.blurRadius = radius,
                .cornerRadiusTLX = corner,
                .cornerRadiusTLY = corner,
                .cornerRadiusTRX = corner,
                .cornerRadiusTRY = corner,
                .cornerRadiusBLX = corner,
                .cornerRadiusBLY = corner,
                .cornerRadiusBRX = corner,
                .cornerRadiusBRY = corner,
                .alpha = 1.0f,
                .left = bounds.left,
                .top = bounds.top,
                .right = bounds.right,
                .bottom = bounds.bottom,
                .material = material};
    }

    // A dark backdrop over the whole layer with one tile of glass on it.
    static LayerSettings hyperOsLayer(int radius, uint32_t tileRadius) {
        LayerSettings layer = blurLayer(radius);
        layer.blurRegions = {blurRegion(Rect(kWidth, kHeight), 0.0f, static_cast<uint32_t>(radius),
                                        BlurRegion::kHyperOsPanel),
                             blurRegion(Rect(28, 100, 228, 300), 60.0f, tileRadius,
                                        BlurRegion::kHyperOsGlass)};
        return layer;
    }

    // Edges at odd pixels, which are in the middle of a pixel of the reduced picture.
    static std::vector<LayerSettings> backdrop() {
        return {colorLayer(FloatRect(0, 0, kWidth, kHeight), half3(0.0f, 0.0f, 0.0f)),
                colorLayer(FloatRect(0, 0, kWidth, 101), half3(1.0f, 1.0f, 1.0f)),
                colorLayer(FloatRect(33, 151, 97, 401), half3(1.0f, 0.2f, 0.0f)),
                colorLayer(FloatRect(129, 203, 255, 511), half3(0.0f, 0.4f, 1.0f))};
    }

    std::vector<uint8_t> draw(const DisplaySettings& display,
                              const std::vector<LayerSettings>& layers) {
        auto result = mRE->drawLayers(display, layers, mBuffer, base::unique_fd()).get();
        EXPECT_TRUE(result.ok());
        if (!result.ok()) return {};
        result.value()->waitForever("ReducedBlurBackdropTest");

        const sp<GraphicBuffer>& buffer = mBuffer->getBuffer();
        uint8_t* pixels = nullptr;
        EXPECT_EQ(OK, buffer->lock(GRALLOC_USAGE_SW_READ_OFTEN, reinterpret_cast<void**>(&pixels)));
        if (pixels == nullptr) return {};
        std::vector<uint8_t> copy;
        copy.reserve(buffer->getWidth() * buffer->getHeight() * 4);
        for (uint32_t y = 0; y < buffer->getHeight(); y++) {
            const uint8_t* row = pixels + y * buffer->getStride() * 4;
            copy.insert(copy.end(), row, row + buffer->getWidth() * 4);
        }
        buffer->unlock();
        return copy;
    }

    static int largestDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (a.empty() || a.size() != b.size()) return 255;
        int largest = 0;
        for (size_t i = 0; i < a.size(); i++) {
            largest = std::max(largest, std::abs(a[i] - b[i]));
        }
        return largest;
    }

    void expectSameAsFullSize(const DisplaySettings& display,
                              const std::vector<LayerSettings>& layers, int tolerance = 2) {
        base::SetProperty(kReducedProperty, "0");
        const auto full = draw(display, layers);
        base::SetProperty(kReducedProperty, "1");
        const auto reduced = draw(display, layers);
        EXPECT_LE(largestDifference(full, reduced), tolerance);
    }

    std::unique_ptr<RenderEngine> mRE;
    std::shared_ptr<ExternalTexture> mBuffer;
};

TEST_P(ReducedBlurBackdropTest, looksTheSame) {
    for (const int radius : {20, 50, 94}) {
        SCOPED_TRACE(radius);
        auto layers = backdrop();
        layers.push_back(blurLayer(radius));
        expectSameAsFullSize(displaySettings(), layers);
    }
}

TEST_P(ReducedBlurBackdropTest, looksTheSame_buffer) {
    // Lines of one pixel, which are lost without a filter.
    const auto source = makeBuffer(kWidth, kHeight);
    uint8_t* pixels = nullptr;
    ASSERT_EQ(OK,
              source->getBuffer()->lock(GRALLOC_USAGE_SW_WRITE_OFTEN,
                                        reinterpret_cast<void**>(&pixels)));
    for (uint32_t y = 0; y < kHeight; y++) {
        uint8_t* row = pixels + y * source->getBuffer()->getStride() * 4;
        for (uint32_t x = 0; x < kWidth; x++) {
            const uint8_t value = (x % 2 == 0) ? 255 : 0;
            row[x * 4] = value;
            row[x * 4 + 1] = value;
            row[x * 4 + 2] = y < kHeight / 2 ? value : 255;
            row[x * 4 + 3] = 255;
        }
    }
    source->getBuffer()->unlock();

    LayerSettings layer = colorLayer(FloatRect(0, 0, kWidth, kHeight), half3(0.0f, 0.0f, 0.0f));
    layer.source.buffer.buffer = source;
    layer.source.buffer.isOpaque = true;
    expectSameAsFullSize(displaySettings(), {layer, blurLayer(50)});
}

TEST_P(ReducedBlurBackdropTest, looksTheSame_rotated) {
    DisplaySettings display = displaySettings();
    display.clip = Rect(kHeight, kWidth);
    display.orientation = ui::Transform::ROT_90;
    LayerSettings blur = blurLayer(50);
    blur.geometry.boundaries = FloatRect(0, 0, kHeight, kWidth);
    expectSameAsFullSize(display,
                         {colorLayer(FloatRect(0, 0, kHeight, kWidth), half3(0.1f, 0.1f, 0.1f)),
                          colorLayer(FloatRect(51, 33, 301, 129), half3(1.0f, 0.8f, 0.0f)), blur});
}

TEST_P(ReducedBlurBackdropTest, looksTheSame_partOfTheScreen) {
    auto layers = backdrop();
    layers.push_back(blurLayer(50));
    layers.back().geometry.boundaries = FloatRect(21, 41, 201, 401);
    expectSameAsFullSize(displaySettings(), layers, /*tolerance=*/0);
}

TEST_P(ReducedBlurBackdropTest, looksTheSame_glass) {
    // With the radius of the window, and with another one that is a blur of its own
    for (const uint32_t tileRadius : {50u, 30u}) {
        SCOPED_TRACE(tileRadius);
        auto layers = backdrop();
        layers.push_back(hyperOsLayer(50, tileRadius));
        expectSameAsFullSize(displaySettings(), layers);
    }
}

TEST_P(ReducedBlurBackdropTest, looksTheSame_glassOnPartOfTheScreen) {
    // The blur reads a small copy of the output here.
    auto layers = backdrop();
    layers.push_back(hyperOsLayer(50, 30));
    layers.back().geometry.boundaries = FloatRect(8, 40, 248, 480);
    expectSameAsFullSize(displaySettings(), layers, /*tolerance=*/3);
}

TEST_P(ReducedBlurBackdropTest, keepsThePictureForTheSameId) {
    DisplaySettings display = displaySettings();
    auto layers = backdrop();
    layers.push_back(blurLayer(50));
    display.blurBackdropId = 1;
    display.blurBackdropLayers = layers.size() - 1;
    const auto first = draw(display, layers);

    // The id says that nothing has changed, so this is not looked at.
    layers[1].source.solidColor = half3(0.0f, 1.0f, 0.0f);
    EXPECT_EQ(0, largestDifference(first, draw(display, layers)));

    display.blurBackdropId = 2;
    EXPECT_GT(largestDifference(first, draw(display, layers)), 50);
}

TEST_P(ReducedBlurBackdropTest, keepsThePictureForAnotherRadius) {
    DisplaySettings display = displaySettings();
    display.blurBackdropId = 1;
    display.blurBackdropLayers = backdrop().size();
    const auto drawRadius = [&](int radius) {
        auto layers = backdrop();
        layers.push_back(blurLayer(radius));
        return draw(display, layers);
    };
    const auto first = drawRadius(50);
    const auto larger = drawRadius(94);
    EXPECT_GT(largestDifference(first, larger), 0);
    EXPECT_EQ(0, largestDifference(first, drawRadius(50)));
}

TEST_P(ReducedBlurBackdropTest, drawsAnew_withoutAnId) {
    DisplaySettings display = displaySettings();
    auto layers = backdrop();
    layers.push_back(blurLayer(50));
    display.blurBackdropId = 1;
    display.blurBackdropLayers = layers.size() - 1;
    const auto first = draw(display, layers);
    layers[1].source.solidColor = half3(0.0f, 1.0f, 0.0f);

    // Another display in between, such as a screenshot, takes the place of the picture.
    DisplaySettings other = displaySettings();
    other.namePlusId = "other";
    EXPECT_GT(largestDifference(first, draw(other, layers)), 50);
    EXPECT_GT(largestDifference(first, draw(display, layers)), 50);
}

TEST_P(ReducedBlurBackdropTest, drawsAnew_forOtherLayersThanTheIdIsFor) {
    DisplaySettings display = displaySettings();
    auto layers = backdrop();
    layers.push_back(blurLayer(50));
    display.blurBackdropId = 1;
    display.blurBackdropLayers = 1;
    const auto first = draw(display, layers);
    layers[1].source.solidColor = half3(0.0f, 1.0f, 0.0f);
    EXPECT_GT(largestDifference(first, draw(display, layers)), 50);
}

TEST_P(ReducedBlurBackdropTest, drawsAnew_whenTurnedOff) {
    base::SetProperty(kKeepProperty, "0");
    DisplaySettings display = displaySettings();
    auto layers = backdrop();
    layers.push_back(blurLayer(50));
    display.blurBackdropId = 1;
    display.blurBackdropLayers = layers.size() - 1;
    const auto first = draw(display, layers);
    layers[1].source.solidColor = half3(0.0f, 1.0f, 0.0f);
    EXPECT_GT(largestDifference(first, draw(display, layers)), 50);
}

TEST_P(ReducedBlurBackdropTest, hyperOsGlass_hasARimInTheColorBehindIt) {
    const auto pixels =
            draw(displaySettings(),
                 {colorLayer(FloatRect(0, 0, kWidth, kHeight), half3(0.1f, 0.3f, 0.5f)),
                  hyperOsLayer(50, 50)});
    ASSERT_FALSE(pixels.empty());
    const auto at = [&](uint32_t x, uint32_t y, int channel) -> int {
        return pixels[(y * kWidth + x) * 4 + static_cast<uint32_t>(channel)];
    };
    // The rim is within two dp, which is not more than this on any device.
    constexpr uint32_t kRim = 10;
    int top = 0;
    int left = 0;
    int topRed = 0;
    for (uint32_t i = 0; i < kRim; i++) {
        top = std::max(top, at(128, 100 + i, 2));
        topRed = std::max(topRed, at(128, 100 + i, 0));
        left = std::max(left, at(28 + i, 200, 2));
    }
    const int around = at(128, 50, 2);
    const int fill = at(128, 200, 2);
    EXPECT_GT(fill, around + 10);
    EXPECT_GT(top, fill + 30);
    EXPECT_GT(left, fill + 5);
    EXPECT_GT(top, left + 5);
    EXPECT_GT(top, topRed + 30);
}

// A layer can ask for a backdrop that is only drawn once, with a negative frame rate for its blur.
// That has to work the same with the half-size picture and without it.
class StaticBlurBackdropTest : public ReducedBlurBackdropTest {
protected:
    void SetUp() override {
        ReducedBlurBackdropTest::SetUp();
        mDisplay = displaySettings();
        mDisplay.blurSessionId = 1;
        mLayers = backdrop();
        mLayers.push_back(blurLayer(50));
        mLayers.back().blurThrottlingTargetFps = -1;
    }

    void changeWhatIsBehind() { mLayers[1].source.solidColor = half3(0.0f, 1.0f, 0.0f); }

    template <typename F>
    void withAndWithoutReducedPicture(F test) {
        for (const char* reduced : {"0", "1"}) {
            SCOPED_TRACE(reduced);
            base::SetProperty(kReducedProperty, reduced);
            startAgain();
            test();
        }
    }

    void startAgain() {
        // Each run is a session of its own.
        mDisplay.blurSessionId += 10;
        mLayers[1] = backdrop()[1];
        mLayers.back().blurThrottlingTargetFps = -1;
    }

    DisplaySettings mDisplay;
    std::vector<LayerSettings> mLayers;
};

TEST_P(StaticBlurBackdropTest, looksLikeTheLiveOne) {
    withAndWithoutReducedPicture([&] {
        const auto drawn = draw(mDisplay, mLayers);
        const auto kept = draw(mDisplay, mLayers);
        mLayers.back().blurThrottlingTargetFps = 0;
        const auto live = draw(mDisplay, mLayers);
        EXPECT_LE(largestDifference(live, drawn), 2);
        EXPECT_EQ(0, largestDifference(drawn, kept));
    });
}

TEST_P(StaticBlurBackdropTest, isDrawnOncePerSession) {
    withAndWithoutReducedPicture([&] {
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        EXPECT_EQ(0, largestDifference(first, draw(mDisplay, mLayers)));
        mDisplay.blurSessionId++;
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 50);
    });
}

TEST_P(StaticBlurBackdropTest, isLiveWhenNotAskedFor) {
    withAndWithoutReducedPicture([&] {
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        mLayers.back().blurThrottlingTargetFps = 0;
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 50);
    });
}

TEST_P(StaticBlurBackdropTest, staysWhenAnotherOutputIsDrawnInBetween) {
    withAndWithoutReducedPicture([&] {
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();

        // A screenshot shows what is there now, and doesn't touch the picture of the screen.
        DisplaySettings screenshot = mDisplay;
        screenshot.namePlusId = "screenshot";
        screenshot.skipBlurTracking = true;
        EXPECT_GT(largestDifference(first, draw(screenshot, mLayers)), 50);
        EXPECT_EQ(0, largestDifference(first, draw(mDisplay, mLayers)));
    });
}

TEST_P(StaticBlurBackdropTest, isDrawnAnewForAnotherOrientation) {
    withAndWithoutReducedPicture([&] {
        mDisplay.orientation = ui::Transform::ROT_0;
        const auto first = draw(mDisplay, mLayers);
        mDisplay.orientation = ui::Transform::ROT_180;
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 50);
    });
}

TEST_P(StaticBlurBackdropTest, containsTheBlurOfALowerLayer) {
    LayerSettings lower = blurLayer(30);
    lower.geometry.boundaries = FloatRect(0, 300, kWidth, kHeight);
    lower.uniqueLayerId = 3;
    mLayers.insert(mLayers.end() - 1, lower);
    withAndWithoutReducedPicture([&] {
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        EXPECT_LE(largestDifference(first, draw(mDisplay, mLayers)), 2);
    });
}

TEST_P(StaticBlurBackdropTest, worksWithAnOddSize) {
    // There is no half-size picture of it, but the static one is kept nevertheless.
    mBuffer = makeBuffer(kWidth - 1, kHeight - 1);
    mDisplay.physicalDisplay = Rect(kWidth - 1, kHeight - 1);
    mDisplay.clip = mDisplay.physicalDisplay;
    const auto first = draw(mDisplay, mLayers);
    changeWhatIsBehind();
    EXPECT_LE(largestDifference(first, draw(mDisplay, mLayers)), 2);
}

TEST_P(StaticBlurBackdropTest, staysForAnotherRadius) {
    withAndWithoutReducedPicture([&] {
        mLayers.back().backgroundBlurRadius = 50;
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        mLayers.back().backgroundBlurRadius = 94;
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 0);
        mLayers.back().backgroundBlurRadius = 50;
        EXPECT_EQ(0, largestDifference(first, draw(mDisplay, mLayers)));
    });
}

TEST_P(StaticBlurBackdropTest, staysForAnotherContentId) {
    mDisplay.blurBackdropLayers = mLayers.size() - 1;
    withAndWithoutReducedPicture([&] {
        mDisplay.blurBackdropId++;
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        mDisplay.blurBackdropId++;
        EXPECT_EQ(0, largestDifference(first, draw(mDisplay, mLayers)));

        // The live one must not take the old picture for the new content.
        mLayers.back().blurThrottlingTargetFps = 0;
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 50);
    });
}

TEST_P(StaticBlurBackdropTest, sharesThePictureWithTheLiveOne) {
    mDisplay.blurBackdropId = 1;
    mDisplay.blurBackdropLayers = mLayers.size() - 1;
    mLayers.back().blurThrottlingTargetFps = 0;
    const auto live = draw(mDisplay, mLayers);

    // The id says that nothing has changed, so nothing is drawn again when the option changes.
    changeWhatIsBehind();
    mLayers.back().blurThrottlingTargetFps = -1;
    EXPECT_EQ(0, largestDifference(live, draw(mDisplay, mLayers)));
    mLayers.back().blurThrottlingTargetFps = 0;
    EXPECT_EQ(0, largestDifference(live, draw(mDisplay, mLayers)));
}

TEST_P(StaticBlurBackdropTest, worksWithoutKeepingTheLiveOne) {
    base::SetProperty(kKeepProperty, "0");
    mDisplay.blurBackdropId = 1;
    mDisplay.blurBackdropLayers = mLayers.size() - 1;
    const auto first = draw(mDisplay, mLayers);
    changeWhatIsBehind();
    EXPECT_EQ(0, largestDifference(first, draw(mDisplay, mLayers)));
    mLayers.back().blurThrottlingTargetFps = 0;
    EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 50);
}

TEST_P(StaticBlurBackdropTest, staysLiveBehindGlass) {
    mLayers.back() = hyperOsLayer(50, 50);
    withAndWithoutReducedPicture([&] {
        const auto first = draw(mDisplay, mLayers);
        changeWhatIsBehind();
        EXPECT_GT(largestDifference(first, draw(mDisplay, mLayers)), 20);
    });
}

const auto kEngines = ::testing::Combine(
        ::testing::Values(
                std::make_shared<RenderEngineFactory>("SkiaGLGanesh", RenderEngine::GraphicsApi::GL,
                                                      RenderEngine::SkiaBackend::Ganesh),
                std::make_shared<RenderEngineFactory>("SkiaVkGanesh", RenderEngine::GraphicsApi::Vk,
                                                      RenderEngine::SkiaBackend::Ganesh),
                std::make_shared<RenderEngineFactory>("SkiaVkGraphite",
                                                      RenderEngine::GraphicsApi::Vk,
                                                      RenderEngine::SkiaBackend::Graphite)),
        ::testing::Values(RenderEngine::BlurAlgorithm::KawaseDualFilterV2,
                          RenderEngine::BlurAlgorithm::KawaseDarkmoon));

std::string engineName(const ::testing::TestParamInfo<ReducedBlurBackdropTest::ParamType>& info) {
    const bool isDarkmoon = std::get<1>(info.param) == RenderEngine::BlurAlgorithm::KawaseDarkmoon;
    return std::get<0>(info.param)->name() + (isDarkmoon ? "_Darkmoon" : "_V2");
}

INSTANTIATE_TEST_SUITE_P(BlurTests, ReducedBlurBackdropTest, kEngines, engineName);
INSTANTIATE_TEST_SUITE_P(BlurTests, StaticBlurBackdropTest, kEngines, engineName);

} // namespace
} // namespace android::renderengine
