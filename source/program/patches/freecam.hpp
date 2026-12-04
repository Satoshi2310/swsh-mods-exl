#include "lib.hpp"
#include "external.hpp"
#include "symbols.hpp"
#include "config.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

bool is_freecam = false;

// Input is sampled by HookNpad and consumed by the camera tick.
float move_x = 0.0f;
float move_y = 0.0f;
float look_x = 0.0f;
float look_y = 0.0f;
int vertical_direction = 0;
bool fast_mode = false;
bool slow_mode = false;

float velocity_x = 0.0f;
float velocity_y = 0.0f;
float velocity_z = 0.0f;

u128 pos;

static float apply_deadzone(float value, float deadzone) {
    const float magnitude = std::fabs(value);
    if (magnitude <= deadzone) return 0.0f;
    const float scaled = (magnitude - deadzone) / (1.0f - deadzone);
    return std::copysign(std::min(scaled, 1.0f), value);
}

static void reset_freecam_velocity() {
    velocity_x = 0.0f;
    velocity_y = 0.0f;
    velocity_z = 0.0f;
}

// Select the camera the game is actively rendering through. Picking the first
// allocated camera object can return an inactive/partially initialized camera.
Field::Camera* get_camera() {
    auto objs = Field::getFieldObjects();
    void* camera_inheritance = getClassInheritance<Field::Camera>();
    auto camera = std::find_if(objs.begin(), objs.end(), [camera_inheritance](Field::FieldObject* obj) {
        return Field::checkInheritance(obj, camera_inheritance)
          && reinterpret_cast<Field::Camera*>(obj)->GetCameraIsInUse();
    });
    return camera != objs.end() ? reinterpret_cast<Field::Camera*>(*camera) : nullptr;
}

static void teleport_player_to_camera(Field::Camera* camera) {
    if (!camera || !global_config.freecam.teleport_player) return;

    // FieldObject::position is the same 16-byte field addressed by the
    // existing StorePos/SetPos hooks at object + 0xB0.
    auto player = Field::GetPlayerObject();
    if (!player) return;

    player->position = camera->position;
    player->position_modified = true;

    // Keep the freeze hooks in sync, otherwise they would restore the
    // pre-freecam position on the next player transform update.
    std::memcpy(&pos, &camera->position, sizeof(pos));
}

HOOK_DEFINE_INLINE(Tick) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (!global_config.freecam.active || !is_freecam) return;

        auto camera = get_camera();
        if (!camera) return;

        // The game Tick hook runs once per simulation frame. Use a fixed
        // frame delta here rather than constructing the internal TickManager
        // from a hook callback; its lifetime/API is not safe to assume here.
        constexpr float delta_time = 1.0f / 30.0f;

        auto angles = QuaternionToEuler(&camera->rotation);
        float yaw = angles.yaw + look_x * global_config.freecam.look_sensitivity * delta_time;
        float pitch = angles.pitch + look_y * global_config.freecam.look_sensitivity * delta_time;
        pitch = std::clamp(pitch, global_config.freecam.min_pitch, global_config.freecam.max_pitch);
        camera->rotation = EulerToQuaternion(yaw, pitch, angles.roll);

        // The game's yaw convention is X = sin(yaw), Z = cos(yaw).
        // Include pitch so forward movement follows the camera's full view vector.
        const float horizontal = std::cos(pitch);
        const float forward_x = std::sin(yaw) * horizontal;
        const float forward_y = std::sin(pitch);
        const float forward_z = std::cos(yaw) * horizontal;
        const float right_x = std::cos(yaw);
        const float right_z = -std::sin(yaw);

        float target_x = forward_x * move_y + right_x * move_x;
        float target_y = forward_y * move_y + static_cast<float>(vertical_direction);
        float target_z = forward_z * move_y + right_z * move_x;

        const float input_length = std::sqrt(target_x * target_x + target_y * target_y + target_z * target_z);
        if (input_length > 1.0f) {
            target_x /= input_length;
            target_y /= input_length;
            target_z /= input_length;
        }

        float speed_multiplier = 1.0f;
        // ZR = fast, ZL = slow. L is deliberately not used for speed control.
        if (fast_mode) speed_multiplier = global_config.freecam.fast_multiplier;
        else if (slow_mode) speed_multiplier = global_config.freecam.slow_multiplier;

        const float target_speed = global_config.freecam.move_speed * speed_multiplier;
        target_x *= target_speed;
        target_y *= target_speed;
        target_z *= target_speed;

        const float response = std::max(0.0f, global_config.freecam.acceleration);
        const float smoothing = 1.0f - std::exp(-response * delta_time);
        velocity_x += (target_x - velocity_x) * smoothing;
        velocity_y += (target_y - velocity_y) * smoothing;
        velocity_z += (target_z - velocity_z) * smoothing;

        camera->position.x += velocity_x * delta_time;
        camera->position.y += velocity_y * delta_time;
        camera->position.z += velocity_z * delta_time;
        camera->position_modified = true;
    }
};

// TODO: very hacky, but these hooks preserve the player's original transform
// while the detached camera is being moved.
HOOK_DEFINE_INLINE(StorePos1) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active) pos = *reinterpret_cast<u128*>(ctx->X[20] + 0xb0);
    }
};
HOOK_DEFINE_INLINE(SetPos1) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active && is_freecam) *reinterpret_cast<u128*>(ctx->X[20] + 0xb0) = pos;
    }
};
HOOK_DEFINE_INLINE(StorePos2) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active) pos = *reinterpret_cast<u128*>(ctx->X[19] + 0xb0);
    }
};
HOOK_DEFINE_INLINE(SetPos2) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active && is_freecam) *reinterpret_cast<u128*>(ctx->X[19] + 0xb0) = pos;
    }
};
HOOK_DEFINE_INLINE(StorePos3) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active) pos = *reinterpret_cast<u128*>(ctx->X[0] + 0xb0);
    }
};
HOOK_DEFINE_INLINE(SetPos3) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active && is_freecam) *reinterpret_cast<u128*>(ctx->X[0] + 0xb0) = pos;
    }
};

// Extended cameras are normally activated later by game logic. Force their
// initialization path to mark them in-use, matching the upstream freecam's
// required camera setup.
HOOK_DEFINE_INLINE(EnableExtendedCamera) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active) ctx->W[1] = true;
    }
};

HOOK_DEFINE_INLINE(DisableTerrainCulling1) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active && global_config.freecam.disable_terrain_culling && is_freecam) {
            reinterpret_cast<f32**>(ctx->X[19] + 0xaf0)[0][8] = std::numeric_limits<float>::infinity();
        }
    }
};
HOOK_DEFINE_INLINE(DisableTerrainCulling2) {
    static void Callback(exl::hook::nx64::InlineCtx* ctx) {
        EXL_ASSERT(global_config.initialized);
        if (global_config.freecam.active && global_config.freecam.disable_terrain_culling && is_freecam) {
            reinterpret_cast<f32**>(ctx->X[20] + 0xaf0)[0][8] = std::numeric_limits<float>::infinity();
        }
    }
};

void input_callback(HID::HIDData* data) {
    EXL_ASSERT(global_config.initialized);
    if (!global_config.freecam.active) return;

    const bool toggle = is_newly_pressed(data, HID::NpadButton::R | HID::NpadButton::A);
    const bool teleport = is_freecam && is_newly_pressed(data, HID::NpadButton::R | HID::NpadButton::X);

    if (toggle) {
        is_freecam = !is_freecam;
        reset_freecam_velocity();
    }

    if (teleport) {
        teleport_player_to_camera(get_camera());
    }

    // Consume the toggle chord both when entering and when leaving Freecam.
    if (toggle) data->buttons &= ~static_cast<u64>(HID::NpadButton::R | HID::NpadButton::A);
    if (teleport) data->buttons &= ~static_cast<u64>(HID::NpadButton::R | HID::NpadButton::X);

    if (is_freecam) {
        const float deadzone = std::clamp(global_config.freecam.deadzone, 0.0f, 0.95f);
        move_x = apply_deadzone(data->stick_l.x, deadzone);
        move_y = apply_deadzone(data->stick_l.y, deadzone);
        look_x = apply_deadzone(data->stick_r.x, deadzone);
        look_y = apply_deadzone(data->stick_r.y, deadzone);
        vertical_direction = (is_pressed(data, HID::NpadButton::Up) ? 1 : 0)
                           - (is_pressed(data, HID::NpadButton::Down) ? 1 : 0);
        fast_mode = is_pressed(data, HID::NpadButton::ZR);
        slow_mode = is_pressed(data, HID::NpadButton::ZL);

        // Suppress the game's L-camera reset and consume the freecam modifier
        // chords so they cannot trigger ordinary gameplay actions.
        if (global_config.freecam.block_l_reset) data->buttons &= ~static_cast<u64>(HID::NpadButton::L);
        data->buttons &= ~static_cast<u64>(HID::NpadButton::ZL | HID::NpadButton::ZR);
    } else {
        move_x = move_y = look_x = look_y = 0.0f;
        vertical_direction = 0;
        fast_mode = slow_mode = false;
    }
}

void install_freecam_patch() {
    hid_callbacks.push_back(input_callback);
    Tick::InstallAtOffset(0xcba730 - VER_OFF);
    StorePos1::InstallAtOffset(0x60f5a0);
    SetPos1::InstallAtOffset(0x60f5a4);
    StorePos2::InstallAtOffset(0xd3c36c - VER_OFF);
    SetPos2::InstallAtOffset(0xd3c370 - VER_OFF);
    StorePos3::InstallAtOffset(0xd93780 - VER_OFF);
    SetPos3::InstallAtOffset(0xd93784 - VER_OFF);
    // Disabled: these hooks dereference undocumented object fields at +0xAF0.
    // They are not safe across all field/town scene layouts.
    EnableExtendedCamera::InstallAtOffset(Field::ExtendedCamera::ExtendedCamera_offset + 0x3E0);
}
