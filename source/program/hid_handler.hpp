#pragma once
#include <vector>
#include "lib.hpp"

typedef void HIDCallback(HID::HIDData* data);

std::vector<HIDCallback*> hid_callbacks;
u64 old_buttons = 0;

// TODO: other controllers
HOOK_DEFINE_INLINE(HookNpad) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        auto data = reinterpret_cast<HID::HIDData*>(ctx->X[0]);
        // Preserve the unmodified hardware state for edge detection. Input
        // callbacks may consume buttons before the game receives this sample.
        const u64 sampled_buttons = data->buttons;
        for (auto& callback : hid_callbacks) {
            callback(data);
        }
        old_buttons = sampled_buttons;
    }
};

bool is_any_new(HID::HIDData* data, u64 buttons) {
    return (data->buttons ^ old_buttons) & buttons;
}

bool is_pressed(HID::HIDData* data, u64 buttons) {
    return (data->buttons & buttons) == buttons;
}

bool is_newly_pressed(HID::HIDData* data, u64 buttons) {
    return is_pressed(data, buttons) && is_any_new(data, buttons);
}

void install_hid_patch() {
    HookNpad::InstallAtOffset(HID::PollNpad_offset + 0x84);
}