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

#include <charconv>
#include <cstdint>
#include <string_view>
#include <vector>

#include <gui/LayerState.h>

namespace android::surfaceflinger {

inline std::vector<int> parseBlurBufferReuseUids(std::string_view property) {
    std::vector<int> uids;
    while (!property.empty()) {
        const auto comma = property.find(',');
        const auto entry = property.substr(0, comma);
        if (entry.empty() || entry.front() < '0' || entry.front() > '9') {
            return {};
        }
        int uid;
        const char* const end = entry.data() + entry.size();
        const auto parsed = std::from_chars(entry.data(), end, uid, 10);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return {};
        }
        uids.push_back(uid);
        if (comma == std::string_view::npos) {
            return uids;
        }
        property.remove_prefix(comma + 1);
    }
    // An empty property or a trailing comma selects no senders.
    return {};
}

inline void stripBlurBufferReuseProof(layer_state_t& state) {
    if (state.hasBufferChanges() && state.bufferData) {
        auto& flags = state.bufferData->flags;
        constexpr auto mask =
                static_cast<uint32_t>(BufferData::BufferDataChange::blurImmutableBuffer);
        flags = decltype(state.bufferData->flags){flags.get() & ~mask};
    }
}

} // namespace android::surfaceflinger
