#include "CellularModem.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Network.h>
#include <driver/gpio.h>
#include <esp_netif.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "vendor/uart_eth_modem.h"

namespace {
constexpr gpio_num_t PIN_RX = GPIO_NUM_11;
constexpr gpio_num_t PIN_TX = GPIO_NUM_12;
constexpr gpio_num_t PIN_MRDY = GPIO_NUM_21;
constexpr gpio_num_t PIN_SRDY = GPIO_NUM_5;
constexpr int BAUD_RATE = 2000000;
constexpr uint32_t WORKER_STACK = 8192;
constexpr UBaseType_t COMMAND_QUEUE_DEPTH = 16;
constexpr uint32_t POLL_MS = 4000;
constexpr int RSRP_FLOOR = -140;      // the modem reports -150 when it hears no cell
constexpr int RSRP_REPAINT_STEP = 4;  // dB; smaller changes are not worth an e-ink refresh

constexpr char REPORT_PATH[] = "/4g-status.txt";
constexpr int LOG_CHUNK = 200;
constexpr int REPORT_AT_POLL = 4;  // polls into a search, so the modem had time to scan
constexpr const char* REPORT_COMMANDS[] = {"AT+CFUN?", "AT+CPIN?",   "AT+ECSIMCFG?", "AT+CSQ",     "AT+CEREG?",
                                           "AT+COPS?", "AT+ECBAND?", "AT+CGDCONT?",  "AT+ECSTATUS"};

// Line breaks become spaces, and subscriber and device numbers (14 digits or more) are hidden.
void cleanAnswer(std::string& text) {
  size_t digits = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i < text.size() && text[i] >= '0' && text[i] <= '9') {
      ++digits;
      continue;
    }
    if (digits >= 14) text.replace(i - digits, digits, digits, '*');
    digits = 0;
    if (i < text.size() && (text[i] == '\r' || text[i] == '\n')) text[i] = ' ';
  }
}

// Number after `key` in an AT response, or false when the key is absent.
bool findNumber(const std::string& text, const char* key, int& value) {
  const size_t pos = text.find(key);
  if (pos == std::string::npos) return false;
  const char* start = text.c_str() + pos + strlen(key);
  while (*start == ' ' || *start == ':' || *start == '"' || *start == ',') ++start;
  char* end = nullptr;
  const long number = strtol(start, &end, 10);
  if (end == start) return false;
  value = static_cast<int>(number);
  return true;
}
}  // namespace

CellularModem::CellularModem() = default;
CellularModem::~CellularModem() { end(); }

bool CellularModem::begin() {
  if (commands_) return true;
  Network.begin();
  const esp_err_t isr = gpio_install_isr_service(0);
  if (isr != ESP_OK && isr != ESP_ERR_INVALID_STATE) {
    LOG_ERR("4G", "GPIO interrupt service failed: %d", isr);
    return false;
  }
  commands_ = xQueueCreate(COMMAND_QUEUE_DEPTH, sizeof(Command));
  finished_ = xSemaphoreCreateBinary();
  statusMutex_ = xSemaphoreCreateMutex();
  const bool ready = commands_ && finished_ && statusMutex_ &&
                     xTaskCreate(
                         [](void* self) {
                           static_cast<CellularModem*>(self)->run();
                           vTaskDelete(nullptr);
                         },
                         "cellular", WORKER_STACK, this, 3, nullptr) == pdPASS;
  if (ready) return true;
  LOG_ERR("4G", "OOM: modem worker");
  if (commands_) vQueueDelete(commands_);
  if (finished_) vSemaphoreDelete(finished_);
  if (statusMutex_) vSemaphoreDelete(statusMutex_);
  commands_ = nullptr;
  finished_ = nullptr;
  statusMutex_ = nullptr;
  return false;
}

void CellularModem::end() {
  if (!commands_) return;
  const Command quit = Command::Quit;
  xQueueSendToFront(commands_, &quit, portMAX_DELAY);
  xSemaphoreTake(finished_, portMAX_DELAY);
  vQueueDelete(commands_);
  vSemaphoreDelete(finished_);
  vSemaphoreDelete(statusMutex_);
  commands_ = nullptr;
  finished_ = nullptr;
  statusMutex_ = nullptr;
}

bool CellularModem::post(const Command command) {
  if (commands_ && xQueueSend(commands_, &command, 0) == pdTRUE) return true;
  LOG_ERR("4G", "Command %d dropped", static_cast<int>(command));
  return false;
}

CellularModem::Status CellularModem::status() const {
  if (!statusMutex_) return {};
  xSemaphoreTake(statusMutex_, portMAX_DELAY);
  const Status copy = status_;
  xSemaphoreGive(statusMutex_);
  return copy;
}

void CellularModem::publish(const Status& next) {
  xSemaphoreTake(statusMutex_, portMAX_DELAY);
  status_ = next;
  xSemaphoreGive(statusMutex_);
  revision_.fetch_add(1);
}

void CellularModem::setState(const State state) {
  Status next = status_;
  if (next.state == state) return;
  next.state = state;
  if (state != State::Connected) next.carrier[0] = '\0';
  if (state == State::Off || state == State::Checking) next.hasSignal = false;
  publish(next);
}

void CellularModem::run() {
  startModem(false);
  while (true) {
    Command command;
    if (xQueueReceive(commands_, &command, pdMS_TO_TICKS(POLL_MS)) != pdTRUE) {
      poll();
      continue;
    }
    if (command == Command::Quit) break;
    handle(command);
  }
  stopModem();
  LOG_DBG("4G", "Worker stack left: %u bytes", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  xSemaphoreGive(finished_);
}

void CellularModem::handle(const Command command) {
  switch (command) {
    case Command::Connect:
      if (!radioOn_ || !hasIpAddress()) startModem(true);
      break;
    case Command::Disconnect:
      startModem(false);
      break;
    case Command::SwitchSim:
      applySimSwitch();
      break;
    case Command::ModemReady:
      readSimSlot();
      setState(State::Off);
      break;
    case Command::Searching:
      if (!polling_) pollCount_ = 0;
      polling_ = true;
      readSimSlot();
      setState(State::Connecting);
      break;
    case Command::NoSim:
      readSimSlot();
      setState(State::NoSim);
      writeReport("no SIM");
      break;
    case Command::Denied:
      setState(State::Denied);
      writeReport("refused");
      break;
    case Command::Failed:
      setState(State::Failed);
      writeReport("search failed");
      break;
    case Command::NoModem:
      setState(State::NoModem);
      break;
    case Command::Refresh:
      poll();
      break;
    case Command::Quit:
      break;
  }
}

bool CellularModem::startModem(const bool radioOn) {
  stopModem();
  setState(radioOn ? State::Connecting : State::Checking);

  UartEthModem::Config config;
  config.uart_num = UART_NUM_1;
  config.baud_rate = BAUD_RATE;
  config.tx_pin = PIN_TX;
  config.rx_pin = PIN_RX;
  config.mrdy_pin = PIN_MRDY;
  config.srdy_pin = PIN_SRDY;
  modem_ = makeUniqueNoThrow<UartEthModem>(config);
  if (!modem_) {
    LOG_ERR("4G", "OOM: modem driver");
    setState(State::Failed);
    return false;
  }
  // Runs on the driver's tasks, which stopModem() joins: only queue, never block.
  modem_->SetNetworkEventCallback([this](const UartEthModem::UartEthModemEvent event, const std::string& detail) {
    using Event = UartEthModem::UartEthModemEvent;
    switch (event) {
      case Event::InFlightMode:
        post(Command::ModemReady);
        break;
      case Event::Connecting:
        post(Command::Searching);
        break;
      case Event::Connected:
        post(Command::Refresh);
        break;
      case Event::ErrorNoSim:
        post(Command::NoSim);
        break;
      case Event::ErrorRegistrationDenied:
        post(Command::Denied);
        break;
      case Event::ErrorInitFailed:
        post(detail.find("not detected") != std::string::npos ? Command::NoModem : Command::Failed);
        break;
      default:
        break;
    }
  });
  const esp_err_t started =
      modem_->Start(radioOn ? UartEthModem::StartMode::kNormal : UartEthModem::StartMode::kFlight);
  if (started != ESP_OK) {
    LOG_ERR("4G", "Modem driver did not start: %s", esp_err_to_name(started));
    modem_.reset();
    setState(State::Failed);
    return false;
  }
  radioOn_ = radioOn;
  return true;
}

void CellularModem::stopModem() {
  polling_ = false;
  if (!modem_) return;
  // The modem has no power switch of its own, so the radio must be off before we stop talking to it.
  std::string response;
  if (modem_->SendAt("AT+CFUN=0", response, 3000) != ESP_OK) LOG_ERR("4G", "Radio off not confirmed");
  modem_->Stop();
  modem_.reset();
  radioOn_ = false;

  // Events the stopped driver left behind must not be read as the next one's.
  Command pending;
  Command kept[COMMAND_QUEUE_DEPTH];
  size_t keptCount = 0;
  while (xQueueReceive(commands_, &pending, 0) == pdTRUE) {
    const bool fromCaller = pending == Command::Connect || pending == Command::Disconnect ||
                            pending == Command::SwitchSim || pending == Command::Quit;
    if (fromCaller && keptCount < COMMAND_QUEUE_DEPTH) kept[keptCount++] = pending;
  }
  for (size_t i = 0; i < keptCount; ++i) xQueueSend(commands_, &kept[i], 0);
}

void CellularModem::applySimSwitch() {
  const SimSlot current = status_.simSlot;
  if (!modem_ || current == SimSlot::Unknown) return;
  const SimSlot target = current == SimSlot::External ? SimSlot::BuiltIn : SimSlot::External;
  const bool reconnect = radioOn_;
  setState(State::Checking);

  std::string response;
  char command[32];
  snprintf(command, sizeof(command), "AT+ECSIMCFG=SimSlot,%d", static_cast<int>(target));
  if (modem_->SendAt("AT+CFUN=0", response, 8000) != ESP_OK) {
    LOG_ERR("4G", "SIM switch: radio did not turn off");
  } else {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (modem_->SendAt(command, response, 5000) != ESP_OK) LOG_ERR("4G", "SIM switch refused");
    // A restarted modem looks for the card again; it never answers this command with OK.
    modem_->SendAt("AT+ECRST", response, 500);
    vTaskDelay(pdMS_TO_TICKS(1500));
  }
  startModem(reconnect);
}

void CellularModem::readSimSlot() {
  if (!modem_) return;
  std::string response;
  if (modem_->SendAt("AT+ECSIMCFG?", response, 3000) != ESP_OK) return;
  int slot = -1;
  if (!findNumber(response, "\"SimSlot\"", slot) || (slot != 0 && slot != 1)) {
    LOG_ERR("4G", "SIM slot not reported");
    return;
  }
  Status next = status_;
  if (next.simSlot == static_cast<SimSlot>(slot)) return;
  next.simSlot = static_cast<SimSlot>(slot);
  publish(next);
}

void CellularModem::writeReport(const char* reason) {
  if (!modem_) return;
  HalFile file;
  const bool saved = Storage.openFileForAppend("4G", REPORT_PATH, file);
  const auto line = [&](const std::string& text) {
    // A log entry holds 256 bytes; the modem's status answer is longer.
    for (size_t at = 0; at < text.size(); at += LOG_CHUNK) LOG_INF("4G", "%.*s", LOG_CHUNK, text.c_str() + at);
    if (saved) {
      file.write(text.data(), text.size());
      file.write("\n", 1);
    }
  };
  char header[64];
  snprintf(header, sizeof(header), "--- %s, SIM slot %d, %lu s after start", reason, static_cast<int>(status_.simSlot),
           millis() / 1000);
  line(header);
  for (const char* command : REPORT_COMMANDS) {
    std::string answer;
    const esp_err_t result = modem_->SendAtCollectUntil(command, answer, 2000, "OK");
    cleanAnswer(answer);
    line(std::string(command) + " ->" + answer + (result == ESP_ERR_TIMEOUT ? " (no answer)" : ""));
  }
}

bool CellularModem::hasIpAddress() const {
  esp_netif_t* netif = modem_ ? modem_->GetNetif() : nullptr;
  esp_netif_ip_info_t info = {};
  return netif && esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0;
}

void CellularModem::poll() {
  if (!modem_ || !polling_) return;
  if (++pollCount_ == REPORT_AT_POLL) writeReport("searching");
  Status next = status_;

  std::string response;
  if (modem_->SendAtCollectUntil("AT+ECSTATUS", response, 1500, "OK") == ESP_OK) {
    int rsrp = 0;
    int band = 0;
    const bool parsed = findNumber(response, "RSRP", rsrp);
    findNumber(response, "Band", band);
    LOG_INF("4G", "Signal: RSRP %d dBm, band %d%s", rsrp, band, parsed ? "" : " (not reported)");
    next.hasSignal = parsed && rsrp < 0 && rsrp > RSRP_FLOOR;
    next.rsrp = rsrp;
    next.band = band;
  }

  const bool online = hasIpAddress();
  if (online) {
    const int registration = modem_->GetCellInfo().stat;
    next.state = registration == 1 || registration == 5 ? State::Connected : State::Connecting;
    if (next.state == State::Connected && next.carrier[0] == '\0') {
      snprintf(next.carrier, sizeof(next.carrier), "%s", modem_->GetCarrierName().c_str());
    }
  }

  const bool signalMoved =
      next.hasSignal != status_.hasSignal ||
      (next.hasSignal && (next.band != status_.band || abs(next.rsrp - status_.rsrp) >= RSRP_REPAINT_STEP));
  if (signalMoved || next.state != status_.state || strcmp(next.carrier, status_.carrier) != 0) {
    const bool cameOnline = next.state == State::Connected && status_.state != State::Connected;
    publish(next);
    if (cameOnline) writeReport("connected");
  }
}
