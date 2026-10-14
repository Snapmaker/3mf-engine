// 会话句柄表（internal）—— 互斥锁 + 句柄→上下文映射 + 自增 id。
#pragma once

#include <memory>
#include <mutex>
#include <unordered_map>

#include "converters/threemf/context.h"
#include "u1c/error.hpp"

namespace u1c {

class SessionTable {
 public:
  // 注册新会话，返回 sid（从 1 自增）
  int add(std::shared_ptr<ConversionContext> ctx);

  // 取会话；无效句柄返回 nullptr（Session 层的 Session 失败文案由调用方产生，
  // 消灭持锁 throw）
  std::shared_ptr<ConversionContext> get(int sid);

  // 释放会话（幂等，不存在也 OK）
  bool remove(int sid);

 private:
  std::mutex mu_;
  std::unordered_map<int, std::shared_ptr<ConversionContext>> map_;
  int next_id_ = 1;
};

SessionTable& sessions();

}  // namespace u1c
