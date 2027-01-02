/*
 * SPDX-FileCopyrightText: Synkaeon
 * SPDX-License-Identifier: Apache-2.0
 */

#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <compositionengine/impl/ClientCompositionRequestCache.h>
#include <gtest/gtest.h>
#include <renderengine/mock/FakeExternalTexture.h>

#include <memory>
#include <vector>

namespace android::compositionengine::impl {
namespace {

using aidl::android::hardware::graphics::common::BufferUsage;

struct BlurBackdropTrackerTest : public testing::Test {
    static LayerFE::LayerSettings appLayer(uint64_t usage = 0) {
        LayerFE::LayerSettings settings;
        settings.geometry.boundaries = FloatRect(0, 0, 100, 200);
        settings.source.buffer.buffer =
                std::make_shared<renderengine::mock::FakeExternalTexture>(100u, 200u, 1ull,
                                                                          PIXEL_FORMAT_RGBA_8888,
                                                                          usage);
        settings.bufferId = 1;
        settings.frameNumber = 10;
        settings.sequence = 1;
        settings.alpha = 1.0f;
        return settings;
    }

    static LayerFE::LayerSettings shadeLayer() {
        LayerFE::LayerSettings settings = appLayer();
        settings.bufferId = 2;
        settings.sequence = 2;
        settings.backgroundBlurRadius = 90;
        return settings;
    }

    uint64_t update(const std::vector<LayerFE::LayerSettings>& layers) {
        mTracker.update(mDisplay, layers);
        return mDisplay.blurBackdropId;
    }

    BlurBackdropTracker mTracker;
    renderengine::DisplaySettings mDisplay;
    std::vector<LayerFE::LayerSettings> mLayers = {appLayer(), shadeLayer()};
};

TEST_F(BlurBackdropTrackerTest, keepsTheIdWhileOnlyTheBlurredLayerChanges) {
    const uint64_t id = update(mLayers);
    EXPECT_NE(0u, id);
    EXPECT_EQ(1u, mDisplay.blurBackdropLayers);

    mLayers[1].frameNumber++;
    mLayers[1].backgroundBlurRadius = 50;
    mLayers.push_back(appLayer());
    EXPECT_EQ(id, update(mLayers));
}

TEST_F(BlurBackdropTrackerTest, changesTheIdWithWhatIsBehind) {
    uint64_t last = update(mLayers);
    const auto expectNewId = [&] {
        const uint64_t id = update(mLayers);
        EXPECT_NE(0u, id);
        EXPECT_NE(last, id);
        last = id;
    };

    // The same buffer with another frame in it
    mLayers[0].frameNumber++;
    expectNewId();
    mLayers[0].geometry.boundaries = FloatRect(0, 1, 100, 201);
    expectNewId();
    mLayers[0].alpha = 0.5f;
    expectNewId();
    mLayers.insert(mLayers.begin(), appLayer());
    expectNewId();
    EXPECT_EQ(2u, mDisplay.blurBackdropLayers);
}

TEST_F(BlurBackdropTrackerTest, changesTheIdWithTheDisplay) {
    uint64_t last = update(mLayers);
    mDisplay.orientation = ui::Transform::ROT_90;
    EXPECT_NE(last, update(mLayers));
    last = mDisplay.blurBackdropId;
    mDisplay.targetLuminanceNits = 200.0f;
    EXPECT_NE(last, update(mLayers));
    last = mDisplay.blurBackdropId;
    mDisplay.blurSessionId++;
    EXPECT_NE(last, update(mLayers));
}

TEST_F(BlurBackdropTrackerTest, changesTheIdWithTheWhitePointOfAnUpperLayer) {
    const uint64_t id = update(mLayers);
    mLayers[1].whitePointNits = 1000.0f;
    EXPECT_NE(id, update(mLayers));
}

TEST_F(BlurBackdropTrackerTest, hasNoIdWithoutABlur) {
    update(mLayers);
    mLayers[1].backgroundBlurRadius = 0;
    EXPECT_EQ(0u, update(mLayers));
    EXPECT_EQ(0u, mDisplay.blurBackdropLayers);
    // Nor with nothing behind it
    EXPECT_EQ(0u, update({shadeLayer()}));
}

TEST_F(BlurBackdropTrackerTest, hasNoIdForUnknownContent) {
    EXPECT_EQ(0u, update({appLayer(static_cast<uint64_t>(BufferUsage::FRONT_BUFFER)),
                          shadeLayer()}));

    // Buffers of a pool have no frame number.
    mLayers[0].frameNumber = 0;
    EXPECT_EQ(0u, update(mLayers));
}

TEST_F(BlurBackdropTrackerTest, hasNoIdOffscreen) {
    mDisplay.skipBlurTracking = true;
    EXPECT_EQ(0u, update(mLayers));
}

TEST_F(BlurBackdropTrackerTest, doesNotShareIdsBetweenOutputs) {
    BlurBackdropTracker other;
    renderengine::DisplaySettings otherDisplay;
    other.update(otherDisplay, mLayers);
    EXPECT_NE(otherDisplay.blurBackdropId, update(mLayers));
}

} // namespace
} // namespace android::compositionengine::impl
