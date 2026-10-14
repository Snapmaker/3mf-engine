#include "engine/sessions.h"

namespace u1c {

SessionTable& sessions() {
  static SessionTable table;
  return table;
}

int SessionTable::add(std::shared_ptr<ConversionContext> ctx) {
  std::lock_guard<std::mutex> lock(mu_);
  int sid = next_id_++;
  map_.emplace(sid, std::move(ctx));
  return sid;
}

std::shared_ptr<ConversionContext> SessionTable::get(int sid) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = map_.find(sid);
  return it == map_.end() ? nullptr : it->second;
}

bool SessionTable::remove(int sid) {
  std::lock_guard<std::mutex> lock(mu_);
  return map_.erase(sid) > 0;
}

}  // namespace u1c
