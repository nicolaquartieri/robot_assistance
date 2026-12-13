#pragma once
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

// HTTPClient and Stream::readStringUntil() poll read() in a tight loop while they wait for data. A
// task waiting that way never yields, which starves the idle task and trips the task watchdog when
// a reply is slow (seen with image requests). Sleeping one tick whenever nothing came back fixes it.
class YieldingClient : public WiFiClientSecure {
 public:
  int read() override {
    int c = WiFiClientSecure::read();
    if (c < 0) vTaskDelay(1);
    return c;
  }
  int read(uint8_t* buf, size_t size) override {
    int n = WiFiClientSecure::read(buf, size);
    if (n <= 0) vTaskDelay(1);
    return n;
  }
};

// Same for the plain (non-TLS) connection used to reach the local Ollama server.
class YieldingPlainClient : public WiFiClient {
 public:
  int read() override {
    int c = WiFiClient::read();
    if (c < 0) vTaskDelay(1);
    return c;
  }
  int read(uint8_t* buf, size_t size) override {
    int n = WiFiClient::read(buf, size);
    if (n <= 0) vTaskDelay(1);
    return n;
  }
};
