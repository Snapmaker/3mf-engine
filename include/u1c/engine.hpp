// u1c 会话引擎公开接口（u1c::engine 命名空间，12 个函数；
// 资产入口 u1c::init 见伞头 u1c.hpp）。
//
// 会话模型：open_project 返回的 session_id 为 int 句柄，其余调用都带句柄，
// close 释放。所有函数线程安全：
// 句柄表互斥 + 每会话互斥（同 sid 串行化，不同 sid 可并发）。
//
// 数据形态：成功值 u1c::Json（插入序保键）；
// 入参字符串一律 UTF-8。错误一律显式返回 Result<Json>——业务失败（校验/
// 解析/容器/会话）→ err（u1c::Error，文案即数据）；残余异常（Init 懒装载/
// 三方逃逸）由入口内 guarded() 漏斗兜成 err（两级模型见 result.hpp）。
#pragma once

#include <string>

#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::engine {

// ---- 会话（页1 打开）-------------------------------------------------------

// C: u1c_open —— 解析源 3mf 并装载模板，成功值 {session_id, machine, filaments, …}
Result<Json> open_project(const std::string& path,
                          const std::string& template_path = "",
                          const std::string& rules_path = "");

// ---- 机型（页2 置顶卡）-----------------------------------------------------

// C: u1c_get_machine_options —— 机型（喷嘴变体）信息 + 全部可选变体
Result<Json> get_machine_options(int sid);

// C: u1c_set_machine_options —— 改选机型（工艺建议重算 + 耗材预设恢复自动）
Result<Json> set_machine_options(int sid, const std::string& machine_id);

// ---- 耗材（页2）------------------------------------------------------------

// C: u1c_get_filament_options —— 每源槽建议大类 + 1:1 计划 + 逐槽预设下拉
Result<Json> get_filament_options(int sid);

// C: u1c_set_filament_options —— 用户改选大类；type_overrides 为 null 或
// {"源槽序号": "大类"}（键为字符串数字）
Result<Json> set_filament_options(int sid, const Json& type_overrides);

// ---- 差异（页3）------------------------------------------------------------

// C: u1c_diff_craft —— 工艺差异项 {total, diffs[], skipped}；键集合与 convert 共用
Result<Json> diff_craft(int sid);

// ---- 工艺预设（页4）--------------------------------------------------------

// C: u1c_get_process_options / u1c_set_process_options
Result<Json> get_process_options(int sid);
Result<Json> set_process_options(int sid, const std::string& preset_id);

// ---- 耗材预设（预留接口）---------------------------------------------------

// C: u1c_get_preset_options / u1c_set_preset_options（校验长度 == 输出槽数）
Result<Json> get_preset_options(int sid);
Result<Json> set_preset_options(int sid, const Json& preset_ids);

// ---- 转换（页5/6）----------------------------------------------------------

// C: u1c_convert —— 执行完整迁移管道，写出 3mf，成功值为完整报告 dict
Result<Json> convert(int sid, const std::string& out_path);

// C: u1c_close —— 释放会话（幂等；成功值 {"ok": true}）
Result<Json> close(int sid);

}  // namespace u1c::engine
