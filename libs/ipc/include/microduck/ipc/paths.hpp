#pragma once

inline constexpr char TOF_STATE_SOCK[] = "/run/microduck/tof/state.sock";
inline constexpr char TOF_FAST_SOCK[] = "/run/microduck/tof/state-fast.sock";
inline constexpr char TOF_CONTROL_SOCK[] = "/run/microduck/tof/control.sock";
inline constexpr char TOF_CONFIG[] = "/etc/microduck/tof.conf";
inline constexpr char CAM_STATE_SOCK[] = "/run/microduck/cam/state.sock";
inline constexpr char CAM_CONTROL_SOCK[] = "/run/microduck/cam/control.sock";
inline constexpr char CAM_STREAM_SOCK[] = "/run/microduck/cam/stream.sock";
inline constexpr char CAM_WARM_SOCK[] = "/run/microduck/cam/warm.sock";
inline constexpr char BRIDGE_SOCK[] = "/run/microduck/imu/bridge.sock";
inline constexpr char BRIDGE_TTY[] = "/dev/microduck-bridge";
inline constexpr char IMU_STATE_SOCK[] = "/run/microduck/imu/state.sock";
inline constexpr char IMU_FAST_SOCK[] = "/run/microduck/imu/state-1khz.sock";
inline constexpr char IMU_CONTROL_SOCK[] = "/run/microduck/imu/control.sock";
inline constexpr char GAMEPAD_STATE_SOCK[] = "/run/microduck/gamepad/state.sock";
inline constexpr char GAMEPAD_FAST_SOCK[] = "/run/microduck/gamepad/state-1khz.sock";
inline constexpr char GAMEPAD_CONTROL_SOCK[] = "/run/microduck/gamepad/control.sock";
inline constexpr char VOICE_SOCK[] = "/run/microduck/voice/fridayd.sock";
inline constexpr char CAM_CONFIG[] = "/etc/microduck/cam.conf";
inline constexpr char GAMEPAD_CONFIG[] = "/etc/microduck/gamepad.conf";
inline constexpr char VOICE_CONFIG[] = "/etc/microduck/voice.conf";
inline constexpr char SECRETS_ENV[] = "/etc/microduck/secrets.env";
inline constexpr char VIEW_STATIC_DIR[] = "/usr/share/microduck/view/static";
inline constexpr char VOICE_MODELS_DIR[] = "/usr/share/microduck/models/voice";
inline constexpr char ASR_MODELS_DIR[] = "/usr/share/microduck/models/asr";
