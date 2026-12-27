/**
 * GENI Telemetry Decoder Implementation
 * 
 * Reference: reference/alpha-hwr/src/alpha_hwr/protocol/telemetry_decoder.py
 */

#include "telemetry_decoder.h"
#include "codec.h"
#include <cmath>
#include <limits>

namespace esphome {
namespace alpha_hwr {
namespace protocol {

EnergyTelemetry decode_energy_payload(const uint8_t* payload, size_t len) {
  EnergyTelemetry result;

  // GENI Class 10 type 232 v1: [object size u24 BE][system_energy f64 BE][system_power f32 BE]...
  // power_and_energy_info_obj (87/1), unitIndex 87 = Ws (joules).
  if (payload == nullptr || len < 3) {
    return result;
  }
  const uint32_t object_size = decode_uint24_be(payload);
  if (object_size > len - 3) {
    return result;
  }

  // System energy (offset 3, double): convert joules to kWh.
  if (object_size >= 8) {
    const double joules = decode_double_be(payload, 3);
    const double kwh = joules / 3600000.0;
    if (std::isfinite(kwh) && kwh >= 0 && kwh <= std::numeric_limits<float>::max()) {
      result.has_energy = true;
      result.energy_kwh = static_cast<float>(kwh);
    }
  }

  // System power (offset 11, float): use the same bounds as motor-state power.
  if (object_size >= 12) {
    float power = decode_float_be(payload, 11);
    if (std::isfinite(power) && power >= 0 && power <= 1000) {
      result.has_power = true;
      result.power_w = power;
    }
  }

  return result;
}

MotorStateTelemetry decode_motor_state_response(const uint8_t* body, size_t len) {
  MotorStateTelemetry result;
  
  // Float array layout:
  // [0] = Voltage AC (V) at offset 0
  // [1] = Voltage DC (V) at offset 4
  // [2] = Current (A) at offset 8
  // [3] = Power (W) at offset 12
  // [4] = DC power (W) at offset 16
  // [5] = Speed (RPM) at offset 20
  // [6] = Converter temp (°C) at offset 24; NaN in the captured HWR replies
  // [7-8] = Inverter/aux temp at offsets 28/32; NaN/zero in all 42 HWR replies, not exposed

  // AC voltage (offset 0, float[0])
  if (len >= 4) {
    float voltage_ac = decode_float_be(body, 0);
    if (!std::isnan(voltage_ac) && voltage_ac >= 0 && voltage_ac <= 500) {
      result.has_voltage_ac = true;
      result.voltage_ac_v = voltage_ac;
    }
  }
  
  // DC voltage (offset 4, float[1])
  if (len >= 8) {
    float voltage_dc = decode_float_be(body, 4);
    if (!std::isnan(voltage_dc) && voltage_dc >= 0 && voltage_dc <= 500) {
      result.has_voltage_dc = true;
      result.voltage_dc_v = voltage_dc;
    }
  }
  
  // Current (offset 8, float[2])
  if (len >= 12) {
    float current = decode_float_be(body, 8);
    if (!std::isnan(current) && current >= 0 && current <= 50) {
      result.has_current = true;
      result.current_a = current;
    }
  }
  
  // Power (offset 12, float[3])
  if (len >= 16) {
    float power = decode_float_be(body, 12);
    if (!std::isnan(power) && power >= 0 && power <= 1000) {
      result.has_power = true;
      result.power_w = power;
    }
  }
  
  // DC power (offset 16, float[4])
  if (len >= 20) {
    float power = decode_float_be(body, 16);
    if (std::isfinite(power) && power >= 0 && power <= 1000) {
      result.has_dc_power = true;
      result.dc_power_w = power;
    }
  }

  // Speed/RPM (offset 20, float[5])
  if (len >= 24) {
    float rpm = decode_float_be(body, 20);
    if (!std::isnan(rpm) && rpm >= 0 && rpm <= 10000) {
      result.has_speed = true;
      result.speed_rpm = rpm;
    }
  }
  
  // Converter temperature (offset 24, float[6])
  if (len >= 28) {
    float temp = decode_float_be(body, 24);
    // Allow NaN for temperature - it means sensor not available
    if (std::isnan(temp) || (temp >= -20 && temp <= 120)) {
      result.has_converter_temp = true;
      result.converter_temperature_c = temp;
    }
  }
  
  return result;
}

FlowPressureTelemetry decode_flow_pressure_response(const uint8_t* body, size_t len) {
  FlowPressureTelemetry result;
  
  // Float array layout:
  // [0-4] = Reserved/unknown
  // [5] = Differential temperature at offset 20; NaN in all 112 HWR replies, not exposed
  // [6] = Flow rate (m³/h) at offset 24
  // [7] = Head pressure (m) at offset 28
  // [8] = Inlet pressure (bar) at offset 32 - often NaN
  // [9] = Outlet pressure (bar) at offset 36 - often NaN

  // Flow rate (offset 24, float[6])
  if (len >= 28) {
    float flow = decode_float_be(body, 24);
    if (!std::isnan(flow) && flow >= 0 && flow <= 100) {
      result.has_flow = true;
      result.flow_m3h = flow;
    }
  }
  
  // Head (offset 28, float[7])
  if (len >= 32) {
    float head = decode_float_be(body, 28);
    if (!std::isnan(head) && head >= 0 && head <= 50) {
      result.has_head = true;
      result.head_m = head;
    }
  }
  
  // Inlet pressure (offset 32, float[8]) - may be NaN
  if (len >= 36) {
    float inlet_pressure = decode_float_be(body, 32);
    // Allow NaN for pressure sensors
    if (std::isnan(inlet_pressure) || (inlet_pressure >= 0 && inlet_pressure <= 20)) {
      result.has_inlet_pressure = true;
      result.inlet_pressure_bar = inlet_pressure;
    }
  }
  
  // Outlet pressure (offset 36, float[9]) - may be NaN
  if (len >= 40) {
    float outlet_pressure = decode_float_be(body, 36);
    // Allow NaN for pressure sensors
    if (std::isnan(outlet_pressure) || (outlet_pressure >= 0 && outlet_pressure <= 20)) {
      result.has_outlet_pressure = true;
      result.outlet_pressure_bar = outlet_pressure;
    }
  }
  
  return result;
}

TemperatureTelemetry decode_temperature_response(const uint8_t* body, size_t len) {
  TemperatureTelemetry result;
  
  // Float array layout:
  // [0] = Media temperature (°C) at offset 0
  // [1] = PCB temperature (°C) at offset 4
  // [2] = Control box temperature (°C) at offset 8
  
  // Media temperature (offset 0, float[0])
  if (len >= 4) {
    float temp = decode_float_be(body, 0);
    if (!std::isnan(temp) && temp >= -20 && temp <= 100) {
      result.has_media_temp = true;
      result.media_temperature_c = temp;
    }
  }
  
  // PCB temperature (offset 4, float[1])
  if (len >= 8) {
    float temp = decode_float_be(body, 4);
    if (!std::isnan(temp) && temp >= -20 && temp <= 150) {
      result.has_pcb_temp = true;
      result.pcb_temperature_c = temp;
    }
  }
  
  // Control box temperature (offset 8, float[2])
  if (len >= 12) {
    float temp = decode_float_be(body, 8);
    if (!std::isnan(temp) && temp >= -20 && temp <= 150) {
      result.has_control_box_temp = true;
      result.control_box_temperature_c = temp;
    }
  }
  
  return result;
}

bool decode_faults_payload(const uint8_t* payload, size_t len, AlarmWarningTelemetry& faults) {
  if (payload == nullptr || len < 5) {
    return false;
  }
  const uint32_t object_size = decode_uint24_be(payload);
  if (object_size != len - 3) {
    return false;
  }
  const uint16_t count = decode_uint16_be(payload, 3);
  if (object_size != 2 + static_cast<size_t>(count) * 4) {
    return false;
  }

  faults.codes.clear();
  faults.codes.reserve(count);
  for (size_t i = 0; i < count; i++) {
    const uint16_t code = decode_uint16_be(payload, 5 + 4 * i);
    if (code != 0) {
      faults.codes.push_back(code);
    }
  }
  return true;
}

}  // namespace protocol
}  // namespace alpha_hwr
}  // namespace esphome
