#include "release.h"

#include <format>
#include <memory>
#include <utility>

#include "launch.h"

namespace larp::launcher {

namespace {

// A small JSON reader: the whole value as a tree. Numbers are kept as their text.
struct Json {
  enum class Type : unsigned char { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool flag = false;
  std::string text;  // String, Number
  std::vector<Json> items;  // Array
  std::vector<std::pair<std::string, Json>> members;  // Object

  [[nodiscard]] const Json* find(std::string_view key) const noexcept {
    for (const auto& [name, value] : members)
      if (name == key) return &value;
    return nullptr;
  }
  [[nodiscard]] std::string string_of(std::string_view key) const {
    const Json* const v = find(key);
    return v != nullptr && v->type == Type::String ? v->text : std::string();
  }
  [[nodiscard]] bool bool_of(std::string_view key) const noexcept {
    const Json* const v = find(key);
    return v != nullptr && v->type == Type::Bool && v->flag;
  }
};

class Reader {
 public:
  explicit Reader(std::string_view text) : text_(text) {}

  bool value(Json& out, int depth) {
    if (depth > 64) return false;
    blanks();
    if (at_ >= text_.size()) return false;
    const char c = text_[at_];
    if (c == '{') return object(out, depth);
    if (c == '[') return array(out, depth);
    if (c == '"') {
      out.type = Json::Type::String;
      return string(out.text);
    }
    if (word("true")) {
      out.type = Json::Type::Bool;
      out.flag = true;
      return true;
    }
    if (word("false")) {
      out.type = Json::Type::Bool;
      return true;
    }
    if (word("null")) return true;
    const usize from = at_;
    while (at_ < text_.size() && (std::string_view("+-.eE0123456789").find(text_[at_]) != std::string_view::npos)) ++at_;
    if (at_ == from) return false;
    out.type = Json::Type::Number;
    out.text = std::string(text_.substr(from, at_ - from));
    return true;
  }

  bool at_end() {
    blanks();
    return at_ == text_.size();
  }

 private:
  void blanks() {
    while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\r' || text_[at_] == '\n'))
      ++at_;
  }
  bool word(std::string_view w) {
    if (text_.substr(at_, w.size()) != w) return false;
    at_ += w.size();
    return true;
  }
  bool take(char c) {
    blanks();
    if (at_ >= text_.size() || text_[at_] != c) return false;
    ++at_;
    return true;
  }
  bool hex4(unsigned& out) {
    if (at_ + 4 > text_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text_[at_++];
      unsigned d = 0;
      if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
      else return false;
      out = out * 16 + d;
    }
    return true;
  }
  static void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  bool string(std::string& out) {
    if (at_ >= text_.size() || text_[at_] != '"') return false;
    ++at_;
    while (at_ < text_.size()) {
      const char c = text_[at_++];
      if (c == '"') return true;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (at_ >= text_.size()) return false;
      const char e = text_[at_++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          unsigned cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00) {
            // The first half of a pair: the second follows as another \u.
            unsigned low = 0;
            if (text_.substr(at_, 2) == "\\u") {
              at_ += 2;
              if (!hex4(low)) return false;
            }
            cp = (low >= 0xDC00 && low < 0xE000) ? 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
          } else if (cp >= 0xDC00 && cp < 0xE000) {
            cp = 0xFFFD;
          }
          put_utf8(out, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool array(Json& out, int depth) {
    out.type = Json::Type::Array;
    ++at_;
    if (take(']')) return true;
    while (true) {
      Json item;
      if (!value(item, depth + 1)) return false;
      out.items.push_back(std::move(item));
      if (take(']')) return true;
      if (!take(',')) return false;
    }
  }
  bool object(Json& out, int depth) {
    out.type = Json::Type::Object;
    ++at_;
    if (take('}')) return true;
    while (true) {
      blanks();
      std::string key;
      if (!string(key)) return false;
      if (!take(':')) return false;
      Json member;
      if (!value(member, depth + 1)) return false;
      out.members.emplace_back(std::move(key), std::move(member));
      if (take('}')) return true;
      if (!take(',')) return false;
    }
  }

  std::string_view text_;
  usize at_ = 0;
};

}  // namespace

Result<std::vector<Release>> parse_releases(std::string_view json) {
  Json root;
  Reader reader(without_bom(json));
  if (!reader.value(root, 0) || !reader.at_end()) return fail("Forgejo's answer is not JSON");
  if (root.type == Json::Type::Object) {
    // An error answer (`{"message": ...}`), or one release alone.
    if (root.find("tag_name") == nullptr) {
      const std::string message = root.string_of("message");
      return fail(message.empty() ? std::string("Forgejo's answer lists no releases")
                                  : std::format("Forgejo says: {}", message.substr(0, 200)));
    }
    Json list;
    list.type = Json::Type::Array;
    list.items.push_back(std::move(root));
    root = std::move(list);
  }
  if (root.type != Json::Type::Array) return fail("Forgejo's answer lists no releases");
  std::vector<Release> out;
  for (const Json& item : root.items) {
    if (item.type != Json::Type::Object || item.bool_of("draft")) continue;
    Release r;
    r.tag = item.string_of("tag_name");
    if (r.tag.empty()) continue;
    r.title = item.string_of("name");
    r.notes = item.string_of("body");
    r.prerelease = item.bool_of("prerelease");
    r.published = item.string_of("published_at").substr(0, 10);
    // Only a page of the Neo repository is ever opened.
    const std::string page = item.string_of("html_url");
    if (page.starts_with(std::string(kReleasePage) + "/") && page.find_first_of(" \"'<>\\^`{|}\r\n\t") == std::string::npos)
      r.page = page;
    out.push_back(std::move(r));
  }
  return out;
}

std::optional<Release> newest_release(const std::vector<Release>& releases) {
  const Release* best = nullptr;
  u32 best_number = 0;
  for (const Release& r : releases) {
    const std::optional<u32> n = test_number_of(r.tag);
    if (n && (best == nullptr || *n > best_number)) {
      best = &r;
      best_number = *n;
    }
  }
  if (best != nullptr) return *best;
  if (!releases.empty()) return releases.front();
  return std::nullopt;
}

Newer is_newer(const Release& release, std::string_view installed_build) noexcept {
  const std::optional<u32> theirs = test_number_of(release.tag);
  const std::optional<u32> ours = test_number_of(installed_build);
  if (!theirs || !ours) return Newer::Unknown;
  return *theirs > *ours ? Newer::Yes : Newer::No;
}

std::string page_of(const Release& release) {
  return release.page.empty() ? std::string(kReleasePage) : release.page;
}

}  // namespace larp::launcher
