/**
 * GENI Telemetry Decoder
 * 
 * This module decodes Class 10 DataObject telemetry from the pump.
 * It extracts and validates sensor data from raw payload bytes.
 * 
 * Telemetry Objects
 * -----------------
 * The Alpha HWR pump sends telemetry using Class 10 DataObjects:
 * 
 * 1. **Motor State** (type 256, versions 1-3)
 *    - AC/DC voltage, current, AC/DC power, speed, converter temperature
 * 
 * 2. **Flow/Pressure** (type 565, version 2)
 *    - Flow rate, head, inlet pressure, outlet pressure
 * 
 * 3. **Temperature** (type 534, versions 1-2)
 *    - Media temperature, PCB temperature, control box temperature
 * 
 * 4. **Alarms/Warnings** (type 570, version 1)
 *    - Active alarm codes and warning codes
 * 
 * 5. **Cumulative Energy** (Object 87, Sub 1; type 232, version 1)
 *    - Pump energy counter in kWh, converted from joules, and system power
 *
 * Payload Format
 * --------------
 * All telemetry payloads use big-endian encoding:
 * - Floats: IEEE 754 single-precision (4 bytes)
 * - Energy counter: IEEE 754 double-precision (8 bytes)
 * - Integers: Big-endian uint16 (2 bytes)
 * 
 * Values are validated against reasonable ranges to detect corruption.
 * 
 * Reference: reference/alpha-hwr/src/alpha_hwr/protocol/telemetry_decoder.py
 */

#pragma once

#include "esphome/core/component.h"
#include "frame_parser.h"
#include <cstdint>
#include <vector>

namespace esphome {
namespace alpha_hwr {
namespace protocol {

/**
 * Decoded motor state telemetry.
 * 
 * Contains electrical and mechanical motor data from register-read responses.
 * Group floats and validity flags in each snapshot to avoid padding between
 * each bool and the next float on ESP32.
 */
struct MotorStateTelemetry {
  float voltage_ac_v{0};
  float voltage_dc_v{0};
  float current_a{0};
  float power_w{0};
  float dc_power_w{0};
  float speed_rpm{0};
  float converter_temperature_c{0};

  bool has_voltage_ac{false};
  bool has_voltage_dc{false};
  bool has_current{false};
  bool has_power{false};
  bool has_dc_power{false};
  bool has_speed{false};
  bool has_converter_temp{false};
};

/**
 * Decoded cumulative energy and system power telemetry.
 *
 * Contains system totals from OverallEnergyConsumption (type 232, version 1).
 * Energy and power are validated independently. The power field models the
 * documented system totals but is not wired to a separate ESPHome entity.
 */
struct EnergyTelemetry {
  float energy_kwh{0};
  float power_w{0};

  bool has_energy{false};
  bool has_power{false};
};

/**
 * Decoded flow and pressure telemetry.
 */
struct FlowPressureTelemetry {
  float flow_m3h{0};
  float head_m{0};
  float inlet_pressure_bar{0};
  float outlet_pressure_bar{0};

  bool has_flow{false};
  bool has_head{false};
  bool has_inlet_pressure{false};
  bool has_outlet_pressure{false};
};

/**
 * Decoded temperature telemetry.
 */
struct TemperatureTelemetry {
  float media_temperature_c{0};
  float pcb_temperature_c{0};
  float control_box_temperature_c{0};

  bool has_media_temp{false};
  bool has_pcb_temp{false};
  bool has_control_box_temp{false};
};

/**
 * Decoded alarm/warning codes.
 */
struct AlarmWarningTelemetry {
  std::vector<uint16_t> codes;
  
  AlarmWarningTelemetry() : codes() {}
};

/**
 * Decode energy and power from OverallEnergyConsumption (type 232, version 1).
 *
 * Class 10 Object 87, Sub 1 payload format, after removing the frame header and CRC:
 * - Bytes 0-2: Object size (big-endian uint24)
 * - Bytes 3-10: System energy (big-endian IEEE 754 double, joules)
 * - Bytes 11-14: System power (big-endian IEEE 754 float, watts)
 *
 * Converts the pump's cumulative counter from joules to kWh (divide by 3600000).
 * Invalid or truncated objects return no valid fields. Energy and power are
 * validated independently; unavailable energy does not discard valid power.
 *
 * @param payload Size-prefixed object payload (not the full packet)
 * @param len Length of payload
 * @return Decoded energy and power with validation flags
 *
 * Reference: power_and_energy_info_obj.system_energy, GENI unitIndex 87 (Ws)
 */
EnergyTelemetry decode_energy_payload(const uint8_t* payload, size_t len);

/**
 * Decode FaultsByArrayExtended (type 570, version 1).
 *
 * Payload format after the transport strips the frame/type header and CRC:
 * - Bytes 0-2: Object size (big-endian uint24)
 * - Bytes 3-4: Number of ExtendedErrorCode records (big-endian uint16)
 * - Bytes 5+: Records containing error code and subcode (two uint16 each)
 *
 * Only primary error codes are published; malformed arrays leave faults unchanged.
 *
 * @param payload Size-prefixed object payload
 * @param len Length of payload
 * @param faults Output decoded primary fault codes
 * @return True if the complete fault array is valid, including an empty array
 *
 * Reference: GENI profile 52_7, FaultsByArrayExtended and ExtendedErrorCode
 */
bool decode_faults_payload(const uint8_t* payload, size_t len, AlarmWarningTelemetry& faults);

/**
 * Decode motor state from a validated type-256 object reply.
 * 
 * Float array layout for motor state:
 * [0] = Voltage AC (V) at offset 0
 * [1] = Voltage DC (V) at offset 4
 * [2] = Current (A) at offset 8
 * [3] = Power (W) at offset 12
 * [4] = DC power (W) at offset 16
 * [5] = Speed (RPM) at offset 20
 * [6] = Converter temp (°C) at offset 24
 *
 * @param body Object body following the three-byte size
 * @param len Declared object size in bytes
 * @return Decoded motor state with validation flags
 */
MotorStateTelemetry decode_motor_state_response(const uint8_t* body, size_t len);

/**
 * Decode flow/pressure from a validated type-565 object reply.
 * 
 * Float array layout for flow/pressure:
 * [0-5] = Reserved/unknown
 * [6] = Flow rate (m³/h) at offset 24
 * [7] = Head pressure (m) at offset 28
 * [8] = Inlet pressure (bar) at offset 32 - often NaN
 * [9] = Outlet pressure (bar) at offset 36 - often NaN
 * 
 * @param body Object body following the three-byte size
 * @param len Declared object size in bytes
 * @return Decoded flow/pressure with validation flags
 */
FlowPressureTelemetry decode_flow_pressure_response(const uint8_t* body, size_t len);

/**
 * Decode temperature from a validated type-534 object reply.
 * 
 * Float array layout for temperature:
 * [0] = Media temperature (°C) at offset 0
 * [1] = PCB temperature (°C) at offset 4
 * [2] = Control box temperature (°C) at offset 8
 * 
 * @param body Object body following the three-byte size
 * @param len Declared object size in bytes
 * @return Decoded temperature with validation flags
 */
TemperatureTelemetry decode_temperature_response(const uint8_t* body, size_t len);

}  // namespace protocol
}  // namespace alpha_hwr
}  // namespace esphome
