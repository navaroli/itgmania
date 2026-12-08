#ifndef INPUT_HANDLER_BROKEIO_H
#define INPUT_HANDLER_BROKEIO_H

/*
 * -------------------------- NOTE --------------------------
 *
 * This driver reads per-sensor diagnostic state from a brokeIO RP2040
 * (Gamepad HID mode, VID 0x1D50 / PID 0x6181) over its 64-byte HID Feature
 * Report control channel without disrupting standard gamepad input or lights.
 *
 * On Linux, this driver needs user read/write access to the hidraw device,
 * which can be granted via a udev rule such as:
 *
 * KERNEL=="hidraw*", ATTRS{idVendor}=="1d50", ATTRS{idProduct}=="6181",
 * OWNER="dance", GROUP="dance", MODE="0660"
 *
 * -------------------------- NOTE --------------------------
 */

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "InputFilter.h"
#include "InputHandler.h"
#include "PlayerNumber.h"
#include "RageInputDevice.h"
#include "RageThreads.h"
#include "archutils/Common/HidDevice.h"

#define BROKEIO_VID 0x1D50
#define BROKEIO_PID_GAMEPAD 0x6181

#define BROKEIO_CTL_REPORT_SIZE 64
#define BROKEIO_CTL_PROTO_VERSION 1
#define BROKEIO_NUM_MUX_SENSORS 4
#define BROKEIO_STATUS_IDC_FLIP_REV (1u << 4)

struct BrokeIOBitMapping {
  uint32_t bit_position_;
  PlayerNumber pn_;
  PadPanel panel_;
};

#pragma pack(push, 1)
struct BrokeIOStatusReport {
  uint8_t magic[4];             // 0..3:   "BKIO"
  uint8_t proto_version;        // 4:      BROKEIO_CTL_PROTO_VERSION
  uint8_t fw_major;             // 5:      firmware major
  uint8_t fw_minor;             // 6:      firmware minor
  uint8_t fw_patch;             // 7:      firmware patch
  uint8_t input_mode;           // 8:      active input_mode
  uint8_t swap_pad_lights;      // 9:      0 or 1
  uint8_t debounce_press_ms;    // 10:     0..50
  uint8_t debounce_release_ms;  // 11:     0..50
  uint8_t status_flags;         // 12:     BROKEIO_STATUS_* bitmask
  uint8_t reserved0[3];         // 13..15: 0
  uint32_t raw_mux[4];          // 16..31: raw sensor bits for mux 0..3
  uint32_t db_mux[4];           // 32..47: debounced sensor bits for mux 0..3
  uint32_t global_raw;          // 48..51: raw bits for MUX_GLOBAL
  uint32_t uptime_ms;           // 52..55: board_millis()
  uint32_t loop_us;             // 56..59: measured main loop duration in us
  uint32_t reserved1;           // 60..63: 0
};
#pragma pack(pop)

static_assert(
    sizeof(BrokeIOStatusReport) == BROKEIO_CTL_REPORT_SIZE,
    "BrokeIOStatusReport must be exactly 64 bytes");

class InputHandler_BrokeIO : public InputHandler {
 public:
  InputHandler_BrokeIO();
  ~InputHandler_BrokeIO() override;

  std::string GetDeviceSpecificInputString(const DeviceInput& di) override;
  void GetDevicesAndDescriptions(
      std::vector<InputDeviceInfo>& devices_out) override;

  bool IsConnected() { return dev_.IsConnected(); }

  void StartSensorDebugging() override;
  void StopSensorDebugging() override;

 private:
  // Auto-reconnect on transient disconnect; only polled via Feature Report
  // while sensor debugging is active.
  HidDevice dev_ = HidDevice(BROKEIO_VID, BROKEIO_PID_GAMEPAD, -1, true, false);

  bool control_supported_ = false;
  std::atomic<bool> shutdown_{true};
  RageThread* debug_thread_ = nullptr;

  uint32_t prev_raw_mux_[BROKEIO_NUM_MUX_SENSORS] = {};
  uint32_t prev_db_mux_[BROKEIO_NUM_MUX_SENSORS] = {};
  bool has_prev_state_ = false;

  static int InputThread_Start(void* p);
  void InputThreadMain();

  bool ReadStatus(BrokeIOStatusReport& out);
  void ApplySensorReport(const BrokeIOStatusReport& report);
  void ClearSensorStates();
};

#endif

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
