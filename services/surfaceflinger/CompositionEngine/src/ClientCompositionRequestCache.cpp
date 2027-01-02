/*
 * Copyright (C) 2020 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <atomic>

#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <compositionengine/impl/ClientCompositionRequestCache.h>
#include <renderengine/DisplaySettings.h>
#include <renderengine/LayerSettings.h>

namespace android::compositionengine::impl {

namespace {
LayerFE::LayerSettings getLayerSettingsSnapshot(const LayerFE::LayerSettings& settings) {
    LayerFE::LayerSettings snapshot = settings;
    snapshot.source.buffer.buffer = nullptr;
    snapshot.source.buffer.fence = nullptr;
    return snapshot;
}

inline bool equalIgnoringSource(const renderengine::LayerSettings& lhs,
                                const renderengine::LayerSettings& rhs) {
    return lhs.geometry == rhs.geometry && lhs.alpha == rhs.alpha &&
            lhs.sourceDataspace == rhs.sourceDataspace &&
            lhs.colorTransform == rhs.colorTransform &&
            lhs.disableBlending == rhs.disableBlending && lhs.shadow == rhs.shadow &&
            lhs.backgroundBlurRadius == rhs.backgroundBlurRadius &&
            lhs.backgroundBlurScale == rhs.backgroundBlurScale &&
            lhs.stretchEffect == rhs.stretchEffect &&
            lhs.edgeExtensionEffect == rhs.edgeExtensionEffect &&
            lhs.whitePointNits == rhs.whitePointNits && lhs.blurRegions == rhs.blurRegions;
}

inline bool equalIgnoringBuffer(const renderengine::Buffer& lhs, const renderengine::Buffer& rhs) {
    return lhs.useTextureFiltering == rhs.useTextureFiltering &&
            lhs.textureTransform == rhs.textureTransform &&
            lhs.usePremultipliedAlpha == rhs.usePremultipliedAlpha &&
            lhs.isOpaque == rhs.isOpaque && lhs.maxLuminanceNits == rhs.maxLuminanceNits;
}

inline bool equalIgnoringBuffer(const renderengine::LayerSettings& lhs,
                                const renderengine::LayerSettings& rhs) {
    // compare LayerSettings without LayerSettings.PixelSource
    return equalIgnoringSource(lhs, rhs) &&

            // compare LayerSettings.PixelSource without buffer
            lhs.source.solidColor == rhs.source.solidColor &&

            // compare LayerSettings.PixelSource.Buffer without buffer & fence
            equalIgnoringBuffer(lhs.source.buffer, rhs.source.buffer);
}

bool layerSettingsAreEqual(const LayerFE::LayerSettings& lhs, const LayerFE::LayerSettings& rhs) {
    return lhs.bufferId == rhs.bufferId && lhs.frameNumber == rhs.frameNumber &&
            lhs.renderCommandBufferFrameId == rhs.renderCommandBufferFrameId &&
            equalIgnoringBuffer(lhs, rhs);
}

// The same for a layer behind a blur. A picture of it is used for more than one frame, so this also
// compares what hardly ever changes alone.
bool looksTheSame(const LayerFE::LayerSettings& lhs, const LayerFE::LayerSettings& rhs) {
    return layerSettingsAreEqual(lhs, rhs) && lhs.sequence == rhs.sequence &&
            lhs.skipContentDraw == rhs.skipContentDraw &&
            lhs.geometry.originalBounds == rhs.geometry.originalBounds &&
            lhs.geometry.otherCrop == rhs.geometry.otherCrop &&
            lhs.geometry.otherRoundedCornersRadii == rhs.geometry.otherRoundedCornersRadii &&
            lhs.isOpaqueWithClientRoundedCorners == rhs.isOpaqueWithClientRoundedCorners &&
            lhs.blurRegionTransform == rhs.blurRegionTransform && lhs.luts == rhs.luts &&
            lhs.borderSettings == rhs.borderSettings &&
            lhs.boxShadowSettings == rhs.boxShadowSettings;
}

// Whether the settings of a layer tell when its content changes.
bool hasKnownContent(const LayerFE::LayerSettings& settings) {
#ifdef MTK_IN_DISPLAY_FINGERPRINT
    if (settings.enableDither) return false;
#endif
    // The uniforms of an effect can change with the time.
    if (settings.postProcessEffect) return false;
    const auto& buffer = settings.source.buffer.buffer;
    if (buffer == nullptr) return true;
    // A buffer without a frame number comes from a pool and is drawn again with another content, and
    // a front buffer changes while it is shown.
    using aidl::android::hardware::graphics::common::BufferUsage;
    return settings.bufferId != 0 && settings.frameNumber != 0 &&
            (buffer->getUsage() & static_cast<uint64_t>(BufferUsage::FRONT_BUFFER)) == 0;
}

bool samplesBehind(const LayerFE::LayerSettings& settings) {
    return settings.backgroundBlurRadius > 0 || hasVisibleBlurRegion(settings.blurRegions);
}

} // namespace

ClientCompositionRequestCache::ClientCompositionRequest::ClientCompositionRequest(
        const renderengine::DisplaySettings& initDisplay,
        const std::vector<LayerFE::LayerSettings>& initLayerSettings)
      : display(initDisplay) {
    layerSettings.reserve(initLayerSettings.size());
    for (const LayerFE::LayerSettings& settings : initLayerSettings) {
        layerSettings.push_back(getLayerSettingsSnapshot(settings));
    }
}

bool ClientCompositionRequestCache::ClientCompositionRequest::equals(
        const renderengine::DisplaySettings& newDisplay,
        const std::vector<LayerFE::LayerSettings>& newLayerSettings) const {
    return newDisplay == display &&
            std::equal(layerSettings.begin(), layerSettings.end(), newLayerSettings.begin(),
                       newLayerSettings.end(), layerSettingsAreEqual);
}

bool ClientCompositionRequestCache::exists(
        uint64_t bufferId, const renderengine::DisplaySettings& display,
        const std::vector<LayerFE::LayerSettings>& layerSettings) const {
    for (const auto& [cachedBufferId, cachedRequest] : mCache) {
        if (cachedBufferId == bufferId) {
            return cachedRequest.equals(display, layerSettings);
        }
    }
    return false;
}

void ClientCompositionRequestCache::add(uint64_t bufferId,
                                        const renderengine::DisplaySettings& display,
                                        const std::vector<LayerFE::LayerSettings>& layerSettings) {
    const ClientCompositionRequest request(display, layerSettings);
    for (auto& [cachedBufferId, cachedRequest] : mCache) {
        if (cachedBufferId == bufferId) {
            cachedRequest = std::move(request);
            return;
        }
    }

    if (mCache.size() >= mMaxCacheSize) {
        mCache.pop_front();
    }

    mCache.emplace_back(bufferId, std::move(request));
}

void ClientCompositionRequestCache::remove(uint64_t bufferId) {
    for (auto it = mCache.begin(); it != mCache.end(); it++) {
        if (it->first == bufferId) {
            mCache.erase(it);
            return;
        }
    }
}

void BlurBackdropTracker::update(renderengine::DisplaySettings& display,
                                 const std::vector<LayerFE::LayerSettings>& layerSettings) {
    display.blurBackdropId = 0;
    display.blurBackdropLayers = 0;
    const auto blur = std::find_if(layerSettings.begin(), layerSettings.end(), samplesBehind);
    // Screenshots and other offscreen passes are drawn once.
    if (blur == layerSettings.end() || blur == layerSettings.begin() || display.skipBlurTracking ||
        !std::all_of(layerSettings.begin(), blur, hasKnownContent)) {
        mId = 0;
        mLayers.clear();
        return;
    }

    float maxWhitePointNits = 0.0f;
    for (const LayerFE::LayerSettings& settings : layerSettings) {
        maxWhitePointNits = std::max(maxWhitePointNits, settings.whitePointNits);
    }
    const bool isSame = mId != 0 && display == mDisplay &&
            display.tonemapStrategy == mDisplay.tonemapStrategy &&
            display.targetHdrSdrRatio == mDisplay.targetHdrSdrRatio &&
            maxWhitePointNits == mMaxWhitePointNits &&
            std::equal(layerSettings.begin(), blur, mLayers.begin(), mLayers.end(), looksTheSame);
    if (!isSame) {
        // RenderEngine keeps one picture for all outputs, so they must not share an id.
        static std::atomic<uint64_t> sLastId = 0;
        mId = ++sLastId;
        mDisplay = display;
        mMaxWhitePointNits = maxWhitePointNits;
        mLayers.clear();
        mLayers.reserve(static_cast<size_t>(blur - layerSettings.begin()));
        for (auto it = layerSettings.begin(); it != blur; ++it) {
            LayerFE::LayerSettings& snapshot = mLayers.emplace_back(getLayerSettingsSnapshot(*it));
            snapshot.ooprCache = nullptr;
            snapshot.renderCommandBufferConsumer = nullptr;
        }
    }
    display.blurBackdropId = mId;
    display.blurBackdropLayers = mLayers.size();
}

} // namespace android::compositionengine::impl
