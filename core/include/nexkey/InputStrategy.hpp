// SPDX-License-Identifier: MIT
#pragma once

namespace nexkey {

/// The operations a frontend has verified for its currently focused client.
/// These describe the protocol, never the application's name.  Backends fill
/// this structure from Fcitx5 or IBus and the Telex engine remains unaware of
/// any toolkit details.
struct InputCapabilities {
    bool surrounding_text{false};
    bool delete_surrounding{false};
    bool commit_text{false};
    /// Direct replacement is unsafe while a client-side selection exists.
    bool collapsed_cursor{false};
};

enum class InputStrategy {
    Preedit,
    Direct,
};

struct InputStrategyDecision {
    InputStrategy strategy{InputStrategy::Preedit};
    const char* reason{"Gõ trực tiếp chưa được bật"};

    [[nodiscard]] bool is_direct() const { return strategy == InputStrategy::Direct; }
};

/// Choose the transport for a composition.  Telex rewrites previous letters
/// (for example `me` -> `mê`), therefore all four operations are mandatory
/// for direct typing.  A missing or stale capability always falls back to
/// preedit before any document mutation is attempted.
[[nodiscard]] constexpr InputStrategyDecision choose_input_strategy(
    bool direct_requested, const InputCapabilities& capabilities)
{
    if (!direct_requested) {
        return {InputStrategy::Preedit, "Đã tắt gõ trực tiếp trong cài đặt"};
    }
    if (!capabilities.commit_text) {
        return {InputStrategy::Preedit, "Ứng dụng không nhận commit văn bản: dùng preedit"};
    }
    if (!capabilities.surrounding_text || !capabilities.delete_surrounding) {
        return {InputStrategy::Preedit,
                "Ứng dụng không hỗ trợ sửa văn bản đã gõ: dùng preedit"};
    }
    if (!capabilities.collapsed_cursor) {
        return {InputStrategy::Preedit, "Đang có vùng chọn hoặc con trỏ không hợp lệ: dùng preedit"};
    }
    return {InputStrategy::Direct, "Khả năng runtime xác nhận: direct"};
}

} // namespace nexkey
