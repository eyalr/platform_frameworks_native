/*
 * Copyright 2026 The Android Open Source Project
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

#pragma once

#include <cstdint>
#include <memory>
#include <utility>

namespace android::renderengine::skia {

// The key describes the inputs to a submitted asynchronous result in the current
// read slot. A first-frame prime does not establish a key: its rendering path
// is different from ordinary async propagation.
template <typename Key>
class BlurSourceHistory {
public:
    bool matches(uint64_t frame, const Key& key) const {
        return mKey && frame > mFrame && frame - mFrame == 1 && *mKey == key;
    }

    void finishFrame(uint64_t frame, const Key& key, bool reused, bool submitted,
                     std::shared_ptr<const Key> submittedKey = nullptr) {
        if (!submitted) {
            reset();
            return;
        }
        if (!reused) {
            mKey = submittedKey ? std::move(submittedKey) : std::make_shared<const Key>(key);
        }
        mFrame = frame;
    }

    void reset() { mKey.reset(); }

private:
    std::shared_ptr<const Key> mKey;
    uint64_t mFrame = 0;
};

} // namespace android::renderengine::skia
