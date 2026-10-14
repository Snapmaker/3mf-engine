// 几何重定位（切机后逐盘把越界模型平移钳制进新热床）。
// 解析用 pugixml（只读），写路径是 transform 字符串手术（不经 XML 序列化）。
#pragma once

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::geo {

using Bed = std::array<double, 4>;  // (minx, miny, maxx, maxy)

// printable_area 多边形 → 轴对齐包围盒；无有效点返回 nullopt
std::optional<Bed> parse_printable_bbox(const Json& cfg);

// printable_height → float；缺失/非法返回 nullopt
std::optional<double> parse_printable_height(const Json& cfg);

// model_settings.config 的权威盘归属
struct Memberships {
  // (objectid, 第几个实例 0 基) -> 盘号；build 内同 objectid 的 item 按出现次序
  std::map<std::pair<std::string, int>, std::string> members;
  std::vector<std::string> plate_ids;  // 首见序，含空盘在内的全部盘号
};
// 无 plate 段或解析失败 → 值 nullopt（调用方退化为几何聚类）；
// instance_id 非整数 → err（Parse）
Result<std::optional<Memberships>> plate_memberships(const std::optional<std::string>& xml);

// 跨文件几何装载器：3mf 内相对路径（已去前导 /）-> 文本；缺文件 nullopt
using Loader = std::function<std::optional<std::string>(const std::string&)>;

// 逐盘平移钳制主流程。成功返回 (改写后的 model_xml, 报告 info dict)；
// XML 非法/无 item 时原样返回并在 info.note 说明（不是错误）；
// 根文件坏顶点 → err（Parse）
Result<std::pair<std::string, Json>> relocate_plates(const std::string& model_xml,
                                             const std::optional<Bed>& src_bed, const Bed& dst_bed,
                                             const Loader& loader = nullptr,
                                             const std::optional<Memberships>& memberships =
                                                 std::nullopt);

}  // namespace u1c::geo
