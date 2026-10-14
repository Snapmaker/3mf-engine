// 转换器注册表（集中 switch）—— 刻意不用虚基类/自注册：源文件级枚举一目
// 了然后续加格式的接入点，也避开跨编译单元静态初始化顺序问题。功能开关
// 的唯一内核侧落点 = 此处的 switch case（红线 #8：桥导出面/CLI 分发之外
// 不得出现功能 #ifdef；被裁 case 的 Kind 落到 default 返回 fail「未知转换
// 类型」；仅 MESH 配置各 case 全裁，switch 整体随之 #if 掉——仍是同一处
// 落点）。
#include "u1c/converters.hpp"
#include "u1c/error.hpp"

namespace u1c::conv {

Result<Json> convert(Kind kind, const Request& req) {
#if U1C_FEATURE_CONVERT || U1C_FEATURE_STL || U1C_FEATURE_GLB
  switch (kind) {
#if U1C_FEATURE_CONVERT
    case Kind::Threemf:
      return convert_3mf_to_3mf(req);
#endif
#if U1C_FEATURE_STL
    case Kind::Stl:
      return stl_to_3mf(req.source, req.output);
#endif
#if U1C_FEATURE_GLB
    case Kind::Glb:
      return glb_to_3mf(req.source, req.output);
#endif
    default:
      break;
  }
#else
  (void)kind;
  (void)req;  // 仅 MESH 配置：注册表无 case（两参数仅剩报错路径），直落下方
#endif
  return fail(ErrKind::InvalidArgument, "未知转换类型");
}

}  // namespace u1c::conv
