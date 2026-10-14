// 手写 mini ElementTree（internal）—— model_settings.config 的解析 + 重序列化。
//
// 为什么不用 pugixml：本层解析后整体重序列化，输出字节按 ElementTree 形态
// 钉死（空元素写 "<tag />"、属性逃逸 &#13;/&#10;/&#09;、
// PI/注释丢弃、CDATA 并入 text 再逃逸、root.tail 不外发）。pugixml 的序列化
// 形态不同，故按 ET 语义实现本子集。
//
// 语义对齐（CPython 3.12 xml/etree/ElementTree.py，已探针钉死）：
//   解析：<?xml?>/PI/注释/DOCTYPE 丢弃；CDATA → text；实体（五命名 + 数字）
//         解码；字面 \r\n|\r → \n 归一（实体产生的 \r 不动）；重复属性/标签
//         失配/junk after root → 解析失败（false）
//   序列化：空 text 且无子 → "<tag />"；attr 逃逸 &amp; &lt; &gt; &quot;
//         &#13; &#10; &#09;（apos 不逃逸）；text/tail 只逃逸 &amp; &lt; &gt;；
//         root.tail 不输出；text=="<空串>" 与 None 等价（都不写）
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace u1c::et {

struct Node {
  std::string tag;
  std::vector<std::pair<std::string, std::string>> attrs;  // 文档序
  std::string text;  // 空 = ET 的 None/""（序列化等价：不写、允许短路形式）
  std::string tail;
  std::vector<Node> children;

  // 属性读取（无 → nullptr）
  const std::string* get(const std::string& name) const;
  // 属性写入：已有键原位覆值（保属性序），新键追加（对齐 Element.set）
  void set(const std::string& name, std::string value);
};

// 解析（ElementTree.fromstring 语义子集）。失败返回 false（对齐 ParseError，
// 错误文本不外发）。
bool parse(std::string_view xml, Node& root);

// 序列化（ElementTree.tostring(root, encoding="unicode") 语义）
std::string tostring(const Node& root);

// 前序遍历（含自身），tag 精确匹配（对齐 Element.iter(tag)）
void iter(Node& node, const std::string& tag,
          const std::function<void(Node&)>& fn);

}  // namespace u1c::et
