#pragma once

#include <string>
#include <vector>

#include "ThreadPool.h"

class OllamaClient {
   public:
    OllamaClient(std::string host, std::string model);
    bool available() const;
    std::vector<std::string> expand(const std::string& query);

   private:
    std::string host;
    std::string model;
    // A single worker serializes HTTP generation requests in FIFO order.
    ThreadPool queue{1};
};
