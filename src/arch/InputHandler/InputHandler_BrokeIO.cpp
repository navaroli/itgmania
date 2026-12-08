#include "InputHandler_BrokeIO.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "Game.h"
#include "GameState.h"
#include "InputFilter.h"
#include "RageLog.h"
#include "StdString.h"
#include "arch/InputHandler/InputHandler.h"

REGISTER_INPUT_HANDLER_CLASS(BrokeIO);

namespace {

constexpr uint8_t kStatusMagic[4] = {'B', 'K', 'I', 'O'};
constexpr unsigned int kIntensityDebounced = 100;
constexpr unsigned int kIntensityRawOnly = 50;
constexpr unsigned int kIntensityIdle = 0;

// Standard brokeIO pinout (piuio_config.h, non-IDC_FLIP_REV)
constexpr BrokeIOBitMapping kDanceMapStandard[] = {
    {23, PLAYER_1, PadPanel_Up},    {22, PLAYER_1, PadPanel_Down},
    {21, PLAYER_1, PadPanel_Left},  {20, PLAYER_1, PadPanel_Right},
    {4, PLAYER_2, PadPanel_Up},     {3, PLAYER_2, PadPanel_Down},
    {2, PLAYER_2, PadPanel_Left},   {1, PLAYER_2, PadPanel_Right},
};

constexpr BrokeIOBitMapping kPumpMapStandard[] = {
    {23, PLAYER_1, PadPanel_UpLeft},    {22, PLAYER_1, PadPanel_UpRight},
    {21, PLAYER_1, PadPanel_Center},    {20, PLAYER_1, PadPanel_DownLeft},
    {19, PLAYER_1, PadPanel_DownRight}, {4, PLAYER_2, PadPanel_UpLeft},
    {3, PLAYER_2, PadPanel_UpRight},    {2, PLAYER_2, PadPanel_Center},
    {1, PLAYER_2, PadPanel_DownLeft},   {0, PLAYER_2, PadPanel_DownRight},
};

// Prototype July-Dec 2023 brokeIO pinout (IDC_FLIP_REV)
constexpr BrokeIOBitMapping kDanceMapIdcFlip[] = {
    {7, PLAYER_1, PadPanel_Up},     {6, PLAYER_1, PadPanel_Down},
    {5, PLAYER_1, PadPanel_Left},   {4, PLAYER_1, PadPanel_Right},
    {20, PLAYER_2, PadPanel_Up},    {19, PLAYER_2, PadPanel_Down},
    {18, PLAYER_2, PadPanel_Left},  {17, PLAYER_2, PadPanel_Right},
};

constexpr BrokeIOBitMapping kPumpMapIdcFlip[] = {
    {7, PLAYER_1, PadPanel_UpLeft},     {6, PLAYER_1, PadPanel_UpRight},
    {5, PLAYER_1, PadPanel_Center},     {4, PLAYER_1, PadPanel_DownLeft},
    {3, PLAYER_1, PadPanel_DownRight},  {20, PLAYER_2, PadPanel_UpLeft},
    {19, PLAYER_2, PadPanel_UpRight},   {18, PLAYER_2, PadPanel_Center},
    {17, PLAYER_2, PadPanel_DownLeft},  {16, PLAYER_2, PadPanel_DownRight},
};

// Matches PIUIO / LXIO / B2L Foot PCB S0/S1 mux ordering (same as PumpHID).
PadSensor MuxIndexToPadSensor(uint8_t mux_index) {
  switch (mux_index) {
    case 0:
      return PadSensor_RightCenter;
    case 1:
      return PadSensor_LeftCenter;
    case 2:
      return PadSensor_BottomCenter;
    case 3:
      return PadSensor_TopCenter;
    default:
      return PadSensor_Invalid;
  }
}

}  // namespace

InputHandler_BrokeIO::InputHandler_BrokeIO() {
  shutdown_.store(true);

  if (IsConnected()) {
    BrokeIOStatusReport report{};
    if (ReadStatus(report)) {
      control_supported_ = true;
      LOG->Info(
          "BrokeIO connected: firmware v%u.%u.%u (proto=%u, idc_flip=%d, "
          "debounce=%u/%ums)",
          report.fw_major, report.fw_minor, report.fw_patch,
          report.proto_version,
          (report.status_flags & BROKEIO_STATUS_IDC_FLIP_REV) ? 1 : 0,
          report.debounce_press_ms, report.debounce_release_ms);
    } else {
      LOG->Warn(
          "BrokeIO HID device found, but does not expose a compatible BKIO "
          "v%u status feature report; per-sensor diagnostics disabled.",
          BROKEIO_CTL_PROTO_VERSION);
    }
  } else {
    LOG->Warn("BrokeIO enabled, but could not connect to brokeIO HID device.");
  }
}

InputHandler_BrokeIO::~InputHandler_BrokeIO() { StopSensorDebugging(); }

std::string InputHandler_BrokeIO::GetDeviceSpecificInputString(
    const DeviceInput& di) {
  return InputHandler::GetDeviceSpecificInputString(di);
}

void InputHandler_BrokeIO::GetDevicesAndDescriptions(
    std::vector<InputDeviceInfo>& devices_out) {
  // Gamepad button input continues to flow through the OS joystick driver;
  // this handler only supplies per-sensor diagnostic state on demand.
}

bool InputHandler_BrokeIO::ReadStatus(BrokeIOStatusReport& out) {
  std::array<unsigned char, BROKEIO_CTL_REPORT_SIZE + 1> buf{};
  buf[0] = 0x00;  // Report ID 0 (no Report IDs in brokeIO Gamepad descriptor)

  const int res = dev_.GetFeatureReport(buf.data(), buf.size());
  if (res < BROKEIO_CTL_REPORT_SIZE) {
    return false;
  }

  const unsigned char* payload = nullptr;
  if (res >= BROKEIO_CTL_REPORT_SIZE + 1 &&
      std::memcmp(&buf[1], kStatusMagic, sizeof(kStatusMagic)) == 0) {
    payload = &buf[1];
  } else if (std::memcmp(&buf[0], kStatusMagic, sizeof(kStatusMagic)) == 0) {
    payload = &buf[0];
  } else {
    return false;
  }

  std::memcpy(&out, payload, sizeof(BrokeIOStatusReport));
  if (out.proto_version != BROKEIO_CTL_PROTO_VERSION) {
    return false;
  }
  return true;
}

void InputHandler_BrokeIO::ClearSensorStates() {
  if (INPUTFILTER == nullptr) {
    return;
  }
  for (PlayerNumber pn : {PLAYER_1, PLAYER_2}) {
    if (PadSensorState* st = INPUTFILTER->getFullSensorState(pn)) {
      st->Clear();
    }
  }
}

void InputHandler_BrokeIO::StartSensorDebugging() {
  if (debug_thread_ != nullptr) {
    return;
  }

  if (!control_supported_) {
    BrokeIOStatusReport probe{};
    if (ReadStatus(probe)) {
      control_supported_ = true;
    } else {
      return;
    }
  }

  has_prev_state_ = false;
  std::memset(prev_raw_mux_, 0, sizeof(prev_raw_mux_));
  std::memset(prev_db_mux_, 0, sizeof(prev_db_mux_));
  ClearSensorStates();

  shutdown_.store(false);
  debug_thread_ = new RageThread();
  debug_thread_->SetName("BrokeIO debug thread");
  debug_thread_->Create(InputThread_Start, this);
}

void InputHandler_BrokeIO::StopSensorDebugging() {
  if (debug_thread_ != nullptr) {
    shutdown_.store(true);
    debug_thread_->Wait();

    delete debug_thread_;
    debug_thread_ = nullptr;
  }
  ClearSensorStates();
}

int InputHandler_BrokeIO::InputThread_Start(void* p) {
  static_cast<InputHandler_BrokeIO*>(p)->InputThreadMain();
  return 0;
}

void InputHandler_BrokeIO::ApplySensorReport(
    const BrokeIOStatusReport& report) {
  if (INPUTFILTER == nullptr || GAMESTATE == nullptr) {
    return;
  }

  const Game* cur_game = GAMESTATE->GetCurrentGame();
  if (cur_game == nullptr) {
    return;
  }

  const std::string& input_name = cur_game->input_scheme_.name_;
  const bool is_idc_flip =
      (report.status_flags & BROKEIO_STATUS_IDC_FLIP_REV) != 0;

  const BrokeIOBitMapping* mappings = nullptr;
  size_t mapping_count = 0;

  if (EqualsNoCase(input_name, "dance")) {
    mappings = is_idc_flip ? kDanceMapIdcFlip : kDanceMapStandard;
    mapping_count = is_idc_flip ? std::size(kDanceMapIdcFlip)
                                : std::size(kDanceMapStandard);
  } else if (EqualsNoCase(input_name, "pump")) {
    mappings = is_idc_flip ? kPumpMapIdcFlip : kPumpMapStandard;
    mapping_count = is_idc_flip ? std::size(kPumpMapIdcFlip)
                                : std::size(kPumpMapStandard);
  } else {
    return;
  }

  for (uint8_t mux = 0; mux < BROKEIO_NUM_MUX_SENSORS; ++mux) {
    const uint32_t raw_word = report.raw_mux[mux];
    const uint32_t db_word = report.db_mux[mux];

    if (has_prev_state_ && raw_word == prev_raw_mux_[mux] &&
        db_word == prev_db_mux_[mux]) {
      continue;
    }

    const uint32_t changed_mask =
        has_prev_state_
            ? ((raw_word ^ prev_raw_mux_[mux]) | (db_word ^ prev_db_mux_[mux]))
            : 0xFFFFFFFFu;

    const PadSensor sensor = MuxIndexToPadSensor(mux);
    if (sensor == PadSensor_Invalid) {
      continue;
    }

    for (size_t i = 0; i < mapping_count; ++i) {
      const BrokeIOBitMapping& m = mappings[i];
      const uint32_t bit = 1u << m.bit_position_;
      if ((changed_mask & bit) == 0) {
        continue;
      }

      const bool db_pressed = (db_word & bit) != 0;
      const bool raw_pressed = (raw_word & bit) != 0;
      const unsigned int intensity =
          db_pressed ? kIntensityDebounced
                     : (raw_pressed ? kIntensityRawOnly : kIntensityIdle);

      if (PadSensorState* st = INPUTFILTER->getFullSensorState(m.pn_)) {
        st->Set(m.panel_, sensor, intensity);
      }
    }

    prev_raw_mux_[mux] = raw_word;
    prev_db_mux_[mux] = db_word;
  }

  has_prev_state_ = true;
}

void InputHandler_BrokeIO::InputThreadMain() {
  BrokeIOStatusReport report{};

  while (!shutdown_.load()) {
    if (ReadStatus(report)) {
      ApplySensorReport(report);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } else {
      // Back off slightly if the USB device was unplugged or busy.
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
}

/*
 * (c) 2026 navaroli
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, and/or sell copies of the Software, and to permit persons to
 * whom the Software is furnished to do so, provided that the above
 * copyright notice(s) and this permission notice appear in all copies of
 * the Software and that both the above copyright notice(s) and this
 * permission notice appear in supporting documentation.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF
 * THIRD PARTY RIGHTS. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS
 * INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT
 * OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
 * OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
 * OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 */
