// Session handle table (internal): mutex + handle→context map + auto-increment id.
#pragma once

#include <memory>
#include <mutex>
#include <unordered_map>

#include "converters/threemf/context.h"
#include "u1c/error.hpp"

namespace u1c {

class SessionTable {
 public:
  // Registers a new session and returns a sid (auto-incremented from 1)
  int add(std::shared_ptr<ConversionContext> ctx);

  // Fetches a session; returns nullptr for an invalid handle (the Session-layer
  // failure message is produced by the caller, eliminating throws under lock)
  std::shared_ptr<ConversionContext> get(int sid);

  // Releases a session (idempotent, OK even if absent)
  bool remove(int sid);

 private:
  std::mutex mu_;
  std::unordered_map<int, std::shared_ptr<ConversionContext>> map_;
  int next_id_ = 1;
};

SessionTable& sessions();

}  // namespace u1c
