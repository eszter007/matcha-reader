#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstdint>
#include <memory>

class UartEthModem;

// The NT26 modem as a network interface. A worker task owns the driver, since AT commands block
// for up to several seconds; callers queue commands and read a status copy.
class CellularModem {
 public:
  enum class State : uint8_t { Off, Checking, Connecting, Connected, NoModem, NoSim, Denied, Failed };
  enum class SimSlot : int8_t { Unknown = -1, External = 0, BuiltIn = 1 };

  struct Status {
    State state = State::Checking;
    SimSlot simSlot = SimSlot::Unknown;
    bool hasSignal = false;
    int rsrp = 0;  // dBm
    int band = 0;
    char carrier[32] = {0};
  };

  CellularModem();
  ~CellularModem();
  CellularModem(const CellularModem&) = delete;
  CellularModem& operator=(const CellularModem&) = delete;

  // Starts the worker and reads the SIM slot with the radio off.
  bool begin();
  // Turns the radio off and waits for the worker to finish.
  void end();

  void connect() { post(Command::Connect); }
  void disconnect() { post(Command::Disconnect); }
  // Moves to the other SIM slot and reconnects if 4G was on. The modem remembers the slot.
  void switchSim() { post(Command::SwitchSim); }

  Status status() const;
  // Changes whenever status() has something new to show.
  uint32_t revision() const { return revision_.load(); }

 private:
  enum class Command : uint8_t {
    Connect,
    Disconnect,
    SwitchSim,
    ModemReady,
    Searching,
    NoSim,
    Denied,
    Failed,
    NoModem,
    Refresh,
    Quit
  };

  bool post(Command command);
  void run();
  void handle(Command command);
  bool startModem(bool radioOn);
  void stopModem();
  void applySimSwitch();
  void readSimSlot();
  void poll();
  // Appends the modem's raw radio answers to the log and /4g-status.txt on the SD card.
  void writeReport(const char* reason);
  bool hasIpAddress() const;
  void setState(State state);
  void publish(const Status& next);

  std::unique_ptr<UartEthModem> modem_;
  QueueHandle_t commands_ = nullptr;
  SemaphoreHandle_t finished_ = nullptr;
  mutable SemaphoreHandle_t statusMutex_ = nullptr;
  Status status_;
  std::atomic<uint32_t> revision_{0};
  bool radioOn_ = false;  // worker only
  int pollCount_ = 0;     // worker only
  bool polling_ = false;  // worker only: the driver is past its start-up commands
};
