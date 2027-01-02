// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "syntax.hpp"

namespace reader_pdf::detail {
std::vector<std::uint8_t> Resources::read(const Object &object) const {
  const auto input = bytes.subspan(object.streamOffset, object.streamLength);
  const auto &fields = object.value.dictionary;
  const auto *filter = optional(fields, "Filter");
  auto &b = budget;
  b.charge(input.size());
  if (!filter) {
    b.allocate(input.size());
    return {input.begin(), input.end()};
  }

  const auto &value = resolve(*filter);
  const auto &name = value.kind == Kind::ARRAY && value.array.size() == 1 ? value.array.front() : value;
  if (!named(name, "FlateDecode") || !inflate || optional(fields, "DecodeParms")) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF stream filter or parameters");
  }

  const auto cap = std::min(b.limits.maxDecodedBytes, b.limits.maxSyntaxBytes - b.syntax);
  if (!cap) {
    fail(ErrorCode::LIMIT, "No space for decoded PDF content");
  }
  auto result = inflate(input, cap, b.stop);
  if (result.size() > cap) {
    fail(ErrorCode::LIMIT, "Decoded PDF stream exceeds its byte limit");
  }
  b.allocate(result.size());
  b.charge(result.size());
  return result;
}

namespace {
struct State {
  Style graphics;
  TextStyle text;
};

TextOperand operand(Value value, Budget &budget) {
  TextOperand result;
  switch (value.kind) {
  case Kind::NUMBER:
    result.kind = TextOperand::Kind::NUMBER;
    result.number = value.number;
    break;
  case Kind::NAME:
  case Kind::STRING:
    result.kind = value.kind == Kind::NAME ? TextOperand::Kind::NAME : TextOperand::Kind::STRING;
    result.text = std::move(value.text);
    break;
  case Kind::ARRAY:
    result.kind = TextOperand::Kind::ARRAY;
    budget.allocate(sizeof(TextOperand) * value.array.size());
    result.array.reserve(value.array.size());
    for (auto &item : value.array) {
      if (item.kind == Kind::ARRAY) {
        fail(ErrorCode::UNSUPPORTED, "Nested PDF operator arrays");
      }
      result.array.push_back(operand(std::move(item), budget));
    }
    break;
  default:
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF operator operand");
  }
  return result;
}

template <std::size_t N> std::array<double, N> numbers(const Resources &r, const Value &value) {
  const auto &array = r.resolve(value);
  if (array.kind != Kind::ARRAY || array.array.size() != N) {
    fail(ErrorCode::INVALID, "Invalid PDF geometry array");
  }
  std::array<double, N> out;
  for (std::size_t i = 0; i < N; ++i) {
    const auto &v = r.resolve(array.array[i]);
    if (v.kind != Kind::NUMBER || std::abs(v.number) > 1e8) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF geometry coordinate");
    }
    out[i] = v.number;
  }
  return out;
}

void checkMatrix(const Matrix &m) {
  for (double value : {m.a, m.b, m.c, m.d, m.e, m.f}) {
    if (!std::isfinite(value) || std::abs(value) > 1e9) {
      fail(ErrorCode::LIMIT, "PDF transform exceeds numeric bounds");
    }
  }
}

Box formClip(const Matrix &m, const std::array<double, 4> &box, Box clip) {
  if (!((m.a == 0 && m.d == 0) || (m.b == 0 && m.c == 0)) || box[0] >= box[2] || box[1] >= box[3]) {
    fail(ErrorCode::UNSUPPORTED, "Form requires non-rectangular clipping");
  }
  auto a = m.map({box[0], box[1]});
  auto b = m.map({box[2], box[3]});
  return {std::max(clip.left, std::min(a.x, b.x)), std::max(clip.bottom, std::min(a.y, b.y)),
          std::min(clip.right, std::max(a.x, b.x)), std::min(clip.top, std::max(a.y, b.y))};
}

Scan imageSource(const Resources &r, const Object &image) {
  const auto &values = image.value.dictionary;
  keys(values, {"Type", "Subtype", "Width", "Height", "ColorSpace", "BitsPerComponent", "Length", "Filter",
                "Interpolate", "Name"});
  if (const auto *interpolate = optional(values, "Interpolate")) {
    if (interpolate->kind != Kind::BOOLEAN || interpolate->number != 0) {
      fail(ErrorCode::UNSUPPORTED, "Interpolated PDF images are unsupported");
    }
  }
  Scan scan;
  scan.width = positive(r.resolve(required(values, "Width")));
  scan.height = positive(r.resolve(required(values, "Height")));
  scan.offset = image.streamOffset;
  scan.length = image.streamLength;
  if (positive(r.resolve(required(values, "BitsPerComponent"))) != 8) {
    fail(ErrorCode::UNSUPPORTED, "Only 8-bit PDF images are supported");
  }
  const auto &color = r.resolve(required(values, "ColorSpace"));
  if (named(color, "DeviceRGB"))
    scan.components = 3;
  else if (named(color, "DeviceGray"))
    scan.components = 1;
  else
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image color space");
  const auto count = byteCount(scan.width, scan.height, scan.components, r.budget.limits.maxDecodedBytes);
  if (const auto *filter = optional(values, "Filter")) {
    if (named(*filter, "DCTDecode"))
      scan.encoding = ImageEncoding::JPEG;
    else if (named(*filter, "FlateDecode"))
      scan.encoding = ImageEncoding::FLATE;
    else
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image filter");
  } else if (scan.length != count) {
    fail(ErrorCode::INVALID, "PDF image stream size mismatch");
  }
  return scan;
}

struct Frame {
  State state;
  Path path;
  TextState text;
  std::vector<State> stack;
};

const Value &resource(const Resources &r, const Dictionary &local, std::string_view kind, std::string_view name) {
  if (const auto *table = optional(local, kind)) {
    if (const auto *entry = optional(r.dictionary(*table), name)) {
      return *entry;
    }
  }
  fail(ErrorCode::UNSUPPORTED, "Unresolved PDF resource");
}

class Compiler {
public:
  Compiler(const Resources &r, Page &page, FontCache &cache)
      : r(r), page(page), charge([&r](std::size_t work, std::size_t bytes) {
          r.budget.charge(work);
          r.budget.allocate(bytes);
        }),
        fonts(cache) {
  }

  void run(const Dictionary &local, State state, std::string_view commands, std::size_t depth = 0) {
    if (depth >= r.budget.limits.maxDepth || depth >= 64) {
      fail(ErrorCode::LIMIT, "PDF Form XObject depth exceeded");
    }
    if (const auto *cs = optional(local, "ColorSpace")) {
      const auto &spaces = r.dictionary(*cs);
      if (optional(spaces, "DefaultRGB") || optional(spaces, "DefaultGray") || optional(spaces, "DefaultCMYK")) {
        fail(ErrorCode::UNSUPPORTED, "Custom PDF default color spaces");
      }
    }
    Frame f;
    f.state = std::move(state);
    Lexer lexer(commands, r.budget);
    std::vector<TextOperand> args;
    while (true) {
      lexer.skip();
      if (lexer.position == commands.size())
        break;
      const auto ch = commands[lexer.position];
      if (std::string_view("0123456789.+-/[(<").find(ch) != std::string_view::npos) {
        if (args.size() >= 64)
          fail(ErrorCode::LIMIT, "Too many PDF operands");
        args.push_back(operand(lexer.parse(0, false), r.budget));
        continue;
      }
      if (delimiter(static_cast<unsigned char>(ch)))
        fail(ErrorCode::INVALID, "Unexpected PDF content delimiter");
      const auto op = lexer.word();
      execute(op, args, local, f, depth);
      args.clear();
    }
    if (!args.empty() || !f.stack.empty() || f.text.active || f.path.clipping || !f.path.contours.empty()) {
      fail(ErrorCode::UNSUPPORTED, "Unbalanced PDF content state");
    }
  }

private:
  const Resources &r;
  Page &page;
  Charge charge;
  FontCache &fonts;
  std::set<const Object *> forms;

  Letter lookup(const Dictionary &local, std::string_view name, std::string_view bytes) {
    const auto &dictionary = r.dictionary(resource(r, local, "Font", name));
    auto it = fonts.find(&dictionary);
    if (it == fonts.end()) {
      r.budget.allocate(256);
      it = fonts.emplace(&dictionary, loadFace(r, dictionary)).first;
    }
    return it->second(bytes);
  }

  void xobject(const Dictionary &local, const std::string &name, const State &parent, std::size_t depth) {
    const auto &object = r.stream(resource(r, local, "XObject", name));
    const auto &fields = object.value.dictionary;
    const auto &type = required(fields, "Subtype");
    if (named(type, "Image")) {
      const auto &style = parent.graphics;
      checkMatrix(style.ctm);
      if (std::abs(style.ctm.a * style.ctm.d - style.ctm.b * style.ctm.c) < 1e-12) {
        fail(ErrorCode::UNSUPPORTED, "Degenerate image matrix");
      }
      r.budget.allocate(2 * (sizeof(Scan) + sizeof(Item)));
      page.scene.emplace_back(Placement{page.images.size(), style.ctm, style.clip});
      page.images.push_back(imageSource(r, object));
      return;
    }
    if (!named(type, "Form"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF XObject");
    keys(fields, {"Type", "Subtype", "FormType", "BBox", "Matrix", "Resources", "Length", "Filter", "Name"});
    if (const auto *formType = optional(fields, "FormType"); formType && positive(*formType) != 1) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF form type");
    }
    if (!forms.insert(&object).second)
      fail(ErrorCode::INVALID, "Recursive PDF form");
    auto state = parent;
    auto &style = state.graphics;
    if (const auto *matrix = optional(fields, "Matrix")) {
      const auto m = numbers<6>(r, *matrix);
      style.ctm = style.ctm * Matrix{m[0], m[1], m[2], m[3], m[4], m[5]};
    }
    checkMatrix(style.ctm);
    style.clip = formClip(style.ctm, numbers<4>(r, required(fields, "BBox")), style.clip);
    const auto *resources = optional(fields, "Resources");
    auto content = r.read(object);
    run(resources ? r.dictionary(*resources) : local, std::move(state),
        {reinterpret_cast<const char *>(content.data()), content.size()}, depth + 1);
    forms.erase(&object);
  }

  void execute(std::string_view op, std::span<const TextOperand> args, const Dictionary &local, Frame &f,
               std::size_t depth) {
    auto &state = f.state;
    auto &graphics = state.graphics;
    if (op == "q" || op == "Q") {
      if (!args.empty())
        fail(ErrorCode::INVALID, "Unexpected graphics state operands");
      if (op == "q") {
        if (f.stack.size() >= r.budget.limits.maxDepth)
          fail(ErrorCode::LIMIT, "PDF graphics stack exhausted");
        r.budget.allocate(sizeof(State) * 2 + state.text.font.size());
        f.stack.push_back(state);
      } else {
        if (f.stack.empty())
          fail(ErrorCode::INVALID, "Missing saved graphics state");
        state = std::move(f.stack.back());
        f.stack.pop_back();
      }
      return;
    }
    if (op == "Do") {
      if (f.text.active || args.size() != 1 || args.front().kind != TextOperand::Kind::NAME) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF XObject invocation");
      }
      xobject(local, args.front().text, state, depth);
      return;
    }

    const Lookup find = [&](std::string_view name, std::string_view bytes) {
      return lookup(local, name, bytes);
    };
    if (textOperator(op, args, f.text, state.text, graphics, find, page.scene, page.text, charge))
      return;
    if (f.text.active && op != "rg" && op != "RG" && op != "g" && op != "G" && op != "k" && op != "K" && op != "w") {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF text object command");
    }
    if (op == "d" && args.size() == 2 && args[0].kind == TextOperand::Kind::ARRAY && args[0].array.empty() &&
        args[1].kind == TextOperand::Kind::NUMBER)
      return;
    std::array<double, 6> values{};
    if (args.size() > values.size())
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF operator");
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (args[i].kind != TextOperand::Kind::NUMBER)
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF graphics operands");
      values[i] = args[i].number;
    }
    if (!pathOperator(op, std::span(values).first(args.size()), f.path, graphics, page.scene, charge)) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF content operator");
    }
    checkMatrix(graphics.ctm);
  }
};
} // namespace

Page compilePage(const Resources &r, const Value *value, const Dictionary &local, Box crop, FontCache &fonts) {
  Page page;
  page.crop = crop;
  if (!value || value->kind == Kind::NULL_VALUE)
    return page;
  std::string commands;
  auto append = [&](const Value &ref) {
    const auto &object = r.stream(ref);
    keys(object.value.dictionary, {"Length", "Filter"});
    auto bytes = r.read(object);
    r.budget.allocate(bytes.size() + 1);
    if (!bytes.empty())
      commands.append(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    commands += '\n';
  };
  if (value->kind == Kind::ARRAY) {
    for (const auto &ref : value->array)
      append(ref);
  } else
    append(*value);

  State state;
  state.graphics.clip = crop;
  Compiler(r, page, fonts).run(local, std::move(state), commands);
  return page;
}
} // namespace reader_pdf::detail
