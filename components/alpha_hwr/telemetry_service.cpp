/**
 * Telemetry Service Implementation
 * 
 * Manages all telemetry operations for the ALPHA HWR pump.
 * 
 * Reference: reference/alpha-hwr/src/alpha_hwr/services/telemetry.py
 */

#include "telemetry_service.h"

#include <cinttypes>
#include <utility>

#include "transport.h"
#include "codec.h"
#include "frame_builder.h"
#include "frame_parser.h"
#include "response_match.h"
#include "telemetry_decoder.h"
#include "sensor_publisher.h"
#include "control_service.h"

namespace esphome {
namespace alpha_hwr {
namespace services {

TelemetryService::TelemetryService(core::Transport &transport) : transport_(transport) {
  ESP_LOGI(TAG, "TelemetryService created");
}

void TelemetryService::set_sensor_publisher(SensorPublisher* publisher) {
  sensor_publisher_ = publisher;
}

void TelemetryService::set_control_service(ControlService* control_service) {
  control_service_ = control_service;
}

void TelemetryService::start() {
  if (running_) {
    ESP_LOGW(TAG, "Service already running");
    return;
  }
  
  ESP_LOGI(TAG, "Starting telemetry service");
  running_ = true;
}

void TelemetryService::stop() {
  if (!running_) {
    return;
  }
  
  ESP_LOGI(TAG, "Stopping telemetry service");
  running_ = false;
#ifdef USE_TEXT_SENSOR
  fault_poll_ = FaultPoll::IDLE;
  alarms_unsupported_ = false;
  warnings_unsupported_ = false;
#endif
  generation_++;
  energy_read_pending_ = false;
  energy_attempted_ = false;
  energy_read_state_ = EnergyReadState::UNKNOWN;
}

bool TelemetryService::is_running() const {
  return running_;
}

void TelemetryService::send_read_request(uint32_t register_addr) {
  std::vector<uint8_t> packet(11);  // Class 10 read packets are always 11 bytes
  protocol::build_class10_read(register_addr, packet.data());
  
  ESP_LOGV(TAG, "Queueing READ request for register 0x%06" PRIX32, register_addr);
  
  // Telemetry replies are routed by object type in on_packet().
  this->transport_.send_command(std::move(packet));
}

void TelemetryService::poll() {
  if (!running_) {
    ESP_LOGD(TAG, "Service not running, skipping poll");
    return;
  }
  
  ESP_LOGD(TAG, "Polling telemetry registers...");
  
  // Queue energy first when due, so this poll's unawaited reads cannot leave
  // unidentified refusals ahead of its awaited request.
  poll_energy_();

  // Queue all read requests. The transport layer will pace them.
  send_read_request(0x570045); // Motor state
  send_read_request(0x5D0122); // Flow/pressure
  send_read_request(0x5D012C); // Temperature
#ifdef USE_TEXT_SENSOR
  poll_faults_();
#endif
}

void TelemetryService::on_packet(const uint8_t* data, size_t len) {
  protocol::Class10ObjectView object;
  if (!protocol::parse_class10_object(data, len, object)) {
    return;
  }

  // Profile 52_7 defines these layouts. Motor v3's 41-byte body is also
  // confirmed by HWR captures (00 01 00 03). Versions share the decoded prefix.
  const uint8_t* body = object.body;
  const size_t size = object.body_len;
  switch (object.type) {
    case protocol::TYPE_MOTOR_STATE:  // ProtectedMotorStateDetails
      if (sensor_publisher_ && ((object.version == 1 && size >= 37) ||
                                ((object.version == 2 || object.version == 3) && size >= 41))) {
        sensor_publisher_->publish_motor_state(protocol::decode_motor_state_response(body, size));
      }
      break;

    case protocol::TYPE_FLOW_PRESSURE:  // PumpedMediaRelatedProcessValuesExtended
      if (sensor_publisher_ && object.version == 2 && size >= 36) {
        sensor_publisher_->publish_flow_pressure(protocol::decode_flow_pressure_response(body, size));
      }
      break;

    case protocol::TYPE_MEDIA_TEMPERATURE:  // MediaTemperatureInfo; v2 appends steady_state to v1's floats
      if (sensor_publisher_ && ((object.version == 1 && size >= 12) || (object.version == 2 && size >= 13))) {
        sensor_publisher_->publish_temperature(protocol::decode_temperature_response(body, size));
      }
      break;

    case protocol::TYPE_OPERATION_STATUS:  // OperationStatusRequest
      if (control_service_ && object.version == 1 && size >= 7) {
        const uint8_t control_source = body[0];
        const uint8_t operation_mode = body[1];
        const uint8_t control_mode = body[2];
        const float setpoint = protocol::decode_float_be(body, 3);
        control_service_->update_mode_from_notification(control_mode, operation_mode, setpoint, control_source);
      }
      break;

    default:
      ESP_LOGV(TAG, "Unhandled telemetry type %u v%u", object.type, object.version);
      break;
  }
}

#ifdef USE_TEXT_SENSOR
void TelemetryService::poll_faults_() {
  if (!sensor_publisher_ || fault_poll_ == FaultPoll::PENDING || fault_poll_ == FaultPoll::RETRY_PENDING) {
    return;
  }

  const bool alarms = sensor_publisher_->has_alarms_sensor() && !alarms_unsupported_;
  const bool warnings = sensor_publisher_->has_warnings_sensor() && !warnings_unsupported_;
  if (!alarms && !warnings) {
    return;
  }
  if (fault_poll_ != FaultPoll::IDLE && millis() - fault_guard_ms_ < core::Transport::STALE_REPLY_WINDOW_MS) {
    return;
  }

  // Retry the failed instance alone. If that also fails, give the other
  // configured sensor a turn after the same late-reply window.
  const bool retry = fault_poll_ == FaultPoll::RETRY;
  const bool warnings_first = !alarms || (retry && reading_warnings_ && warnings);
  send_fault_read_request(warnings_first, retry);
}

void TelemetryService::send_fault_read_request(bool warnings, bool retry) {
  // Both 88/0 and 88/11 answer with FaultsByArrayExtended (570 v1).
  // Keep the instance here so the callback captures only two words on ESP32.
  reading_warnings_ = warnings;
  fault_poll_ = retry ? FaultPoll::RETRY_PENDING : FaultPoll::PENDING;
  const uint32_t generation = generation_;
  transport_.send_class10_object_read(88, warnings ? 11 : 0, protocol::TYPE_FAULTS, 1,
      [this, generation](bool success, const uint8_t* payload, size_t len) {
        if (generation == generation_ && running_) {
          handle_fault_response(success, payload, len);
        }
      });
}

void TelemetryService::handle_fault_response(bool success, const uint8_t* payload, size_t len) {
  // A short refusal may belong to an unawaited read. Only Unknown Data
  // Item naming Object 88 identifies the fault request.
  protocol::ShortClass10Reply reply;
  if (!success && protocol::parse_short_class10_reply(payload, len, reply) &&
      reply.ack == protocol::ApduAck::UNKNOWN_DATA_ITEM && payload[6] == 88) {
    bool& unsupported = reading_warnings_ ? warnings_unsupported_ : alarms_unsupported_;
    unsupported = true;
    fault_poll_ = FaultPoll::IDLE;
    ESP_LOGW(TAG, "Fault read 88/%u unsupported until reconnect", reading_warnings_ ? 11U : 0U);
    return;
  }

  const bool retry = fault_poll_ == FaultPoll::RETRY_PENDING;
  protocol::AlarmWarningTelemetry faults;
  if (!success || !protocol::decode_faults_payload(payload, len, faults)) {
    if (retry) {
      reading_warnings_ = !reading_warnings_;
    }
    fault_guard_ms_ = millis();
    fault_poll_ = FaultPoll::RETRY;
    ESP_LOGD(TAG, "Fault read failed or invalid, keeping previous codes");
    return;
  }

  // Publishing can synchronously trigger another poll or stop the session.
  // Keep this request pending until the sensor callbacks have returned.
  const uint32_t generation = generation_;
  if (sensor_publisher_) {
    if (reading_warnings_) {
      sensor_publisher_->publish_warnings(faults.codes);
    } else {
      sensor_publisher_->publish_alarms(faults.codes);
    }
  }
  if (generation != generation_) {
    return;
  }

  if (retry) {
    // A delayed reply could have answered the retry. Allow a second
    // reply to drain before requesting the other instance.
    fault_guard_ms_ = millis();
    fault_poll_ = FaultPoll::DRAINING;
  } else if (!reading_warnings_ && !warnings_unsupported_ && sensor_publisher_ &&
             sensor_publisher_->has_warnings_sensor()) {
    send_fault_read_request(true, false);
  } else {
    fault_poll_ = FaultPoll::IDLE;
  }
}
#endif

void TelemetryService::set_energy_read_state_(EnergyReadState state, const char* reason) {
  if (energy_read_state_ == state) {
    return;
  }
  energy_read_state_ = state;
  if (state == EnergyReadState::UNSUPPORTED) {
    ESP_LOGW(TAG, "Energy counter unsupported (%s); disabling energy reads until reconnect",
             reason);
  } else if (state == EnergyReadState::FAILED) {
    ESP_LOGW(TAG, "Energy read failed (%s); preserving the last value and retrying "
                  "on its normal cadence", reason);
  } else if (state == EnergyReadState::AVAILABLE) {
    ESP_LOGI(TAG, "Energy counter available");
  }
}

void TelemetryService::poll_energy_() {
  if (sensor_publisher_ == nullptr || !sensor_publisher_->has_energy_sensor() ||
      energy_read_pending_ || energy_read_state_ == EnergyReadState::UNSUPPORTED) {
    return;
  }
  const uint32_t now = millis();
  if (energy_attempted_ && now - last_energy_attempt_ms_ < energy_update_interval_ms_) {
    return;
  }
  energy_attempted_ = true;
  last_energy_attempt_ms_ = now;
  energy_read_pending_ = true;
  const uint32_t generation = generation_;
  // OverallEnergyConsumption (type 232 v1); successful payloads are validated
  // by Transport before reaching the decoder. No passive energy publication.
  transport_.send_class10_object_read(87, 1, 232, 1,
      [this, generation](bool success, const uint8_t* payload, size_t len) {
        if (generation != generation_ || !running_) {
          return;
        }
        energy_read_pending_ = false;
        if (!success) {
          protocol::ShortClass10Reply reply;
          if (protocol::parse_short_class10_reply(payload, len, reply)) {
            if (reply.ack == protocol::ApduAck::UNKNOWN_CLASS ||
                reply.ack == protocol::ApduAck::UNKNOWN_DATA_ITEM) {
              set_energy_read_state_(EnergyReadState::UNSUPPORTED,
                                     protocol::short_class10_reply_name(reply));
              return;
            }
            set_energy_read_state_(EnergyReadState::FAILED, protocol::short_class10_reply_name(reply));
            return;
          }
          set_energy_read_state_(EnergyReadState::FAILED);
          return;
        }
        protocol::EnergyTelemetry energy = protocol::decode_energy_payload(payload, len);
        if (energy.has_energy) {
          set_energy_read_state_(EnergyReadState::AVAILABLE);
          sensor_publisher_->publish_energy(energy);
        } else {
          set_energy_read_state_(EnergyReadState::FAILED);
        }
      });
}

}  // namespace services
}  // namespace alpha_hwr
}  // namespace esphome
