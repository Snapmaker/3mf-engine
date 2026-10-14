// Hand-written mini ElementTree (internal) — parsing + re-serialization of
// model_settings.config.
//
// Why not pugixml: this layer re-serializes the whole document after parsing,
// and the output bytes are pinned to the ElementTree shape (empty elements
// written as "<tag />", attribute escaping &#13;/&#10;/&#09;, PI/comments
// dropped, CDATA merged into text then escaped, root.tail not emitted).
// pugixml's serialization shape differs, so this subset is implemented per ET
// semantics.
//
// Semantic alignment (CPython 3.12 xml/etree/ElementTree.py, pinned by probes):
//   Parsing: <?xml?>/PI/comments/DOCTYPE dropped; CDATA → text; entities
//         (five named + numeric) decoded; literal \r\n|\r → \n normalization
//         (entity-produced \r untouched); duplicate attributes/tag mismatch/
//         junk after root → parse failure (false)
//   Serialization: empty text and no children → "<tag />"; attr escaping
//         &amp; &lt; &gt; &quot; &#13; &#10; &#09; (apos not escaped); text/
//         tail escape only &amp; &lt; &gt;; root.tail not output; text==""
//         is equivalent to None (neither is written)
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace u1c::et {

struct Node {
  std::string tag;
  std::vector<std::pair<std::string, std::string>> attrs;  // document order
  std::string text;  // empty = ET's None/"" (serialization-equivalent: not written, short form allowed)
  std::string tail;
  std::vector<Node> children;

  // Attribute read (absent → nullptr)
  const std::string* get(const std::string& name) const;
  // Attribute write: existing key overwritten in place (attribute order
  // kept), new key appended (aligned with Element.set)
  void set(const std::string& name, std::string value);
};

// Parse (a semantic subset of ElementTree.fromstring). Returns false on
// failure (aligned with ParseError; the error text is not emitted).
bool parse(std::string_view xml, Node& root);

// Serialize (ElementTree.tostring(root, encoding="unicode") semantics)
std::string tostring(const Node& root);

// Pre-order traversal (including self), exact tag match (aligned with Element.iter(tag))
void iter(Node& node, const std::string& tag,
          const std::function<void(Node&)>& fn);

}  // namespace u1c::et
