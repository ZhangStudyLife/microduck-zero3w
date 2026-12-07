#pragma once

inline constexpr char CAM_STATE_SOCK[] = "/run/microduck/cam/state.sock";
inline constexpr char CAM_CONTROL_SOCK[] = "/run/microduck/cam/control.sock";
inline constexpr char CAM_STREAM_SOCK[] = "/run/microduck/cam/stream.sock";
inline constexpr char IMU_STATE_SOCK[] = "/run/microduck/imu/state.sock";
inline constexpr char IMU_FAST_SOCK[] = "/run/microduck/imu/state-1khz.sock";
inline constexpr char IMU_CONTROL_SOCK[] = "/run/microduck/imu/control.sock";
inline constexpr char GAMEPAD_STATE_SOCK[] = "/run/microduck/gamepad/state.sock";
inline constexpr char GAMEPAD_FAST_SOCK[] = "/run/microduck/gamepad/state-1khz.sock";
inline constexpr char GAMEPAD_CONTROL_SOCK[] = "/run/microduck/gamepad/control.sock";
inline constexpr char VOICE_SOCK[] = "/run/microduck/voice/fridayd.sock";
inline constexpr char CONTROL_SOCK[] = "/run/microduck/control/control.sock";
inline constexpr char CONTROL_STATE_SOCK[] = "/run/microduck/control/state.sock";
inline constexpr char CAM_CONFIG[] = "/etc/microduck/cam.conf";
inline constexpr char GAMEPAD_CONFIG[] = "/etc/microduck/gamepad.conf";
inline constexpr char VOICE_CONFIG[] = "/etc/microduck/voice.conf";
inline constexpr char SECRETS_ENV[] = "/etc/microduck/secrets.env";
inline constexpr char VIEW_STATIC_DIR[] = "/usr/share/microduck/view/static";
inline constexpr char VOICE_MODELS_DIR[] = "/usr/share/microduck/models/voice";
inline constexpr char ASR_MODELS_DIR[] = "/usr/share/microduck/models/asr";
