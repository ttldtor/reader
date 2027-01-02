// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "graphics_resources.hpp"
#include "image_source.hpp"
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
  ColorSpace fillSpace, strokeSpace;
  bool patternSpace{};
  const Object *pattern{}; // Borrowed from the current parser during compilation.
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
  case Kind::DICTIONARY:
    result.kind = TextOperand::Kind::DICTIONARY;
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
  if (!((m.a == 0 && m.d == 0) || (m.b == 0 && m.c == 0)) || box[0] == box[2] || box[1] == box[3]) {
    fail(ErrorCode::UNSUPPORTED, "Form requires non-rectangular clipping");
  }
  auto a = m.map({box[0], box[1]});
  auto b = m.map({box[2], box[3]});
  return {std::max(clip.left, std::min(a.x, b.x)), std::max(clip.bottom, std::min(a.y, b.y)),
          std::min(clip.right, std::max(a.x, b.x)), std::min(clip.top, std::max(a.y, b.y))};
}


struct Frame {
  State state;
  Path path;
  TextState text;
  std::vector<State> stack;
  std::size_t markedDepth{}, compatibilityDepth{};
  bool pageCoordinates{};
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
  Compiler(const Resources &r, Page &page, FontCache &cache, std::shared_ptr<std::set<const Object *>> activeForms = {})
      : r(r), page(page), charge([&r](std::size_t work, std::size_t bytes) {
          r.budget.charge(work);
          r.budget.allocate(bytes);
        }),
        fonts(cache), forms(activeForms ? std::move(activeForms) : std::make_shared<std::set<const Object *>>()) {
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
    const auto &initial = state.graphics.ctm;
    f.pageCoordinates = initial.a == 1 && initial.d == 1 && initial.b == 0 && initial.c == 0 &&
                        initial.e == 0 && initial.f == 0;
    state.graphics.basicStructureOnly = r.budget.limits.basicStructureOnly;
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
        const bool reuse = !r.budget.limits.basicStructureOnly;
        if (reuse && args.size() == args.capacity()) {
          const auto slots = args.empty() ? std::size_t{4} : args.size() * 2;
          r.budget.allocate(slots * sizeof(TextOperand));
          args.reserve(slots);
        }
        if (reuse && std::string_view("0123456789.+-").find(ch) != std::string_view::npos) {
          // Stream coordinates directly into a bounded reusable operand slot.
          // No syntax tree node is created. Charge both the token and its bytes.
          r.budget.charge();
          auto &arg = args.emplace_back();
          arg.number = Lexer::number(lexer.word());
        } else {
          args.push_back(operand(lexer.parse(0, false), r.budget));
        }
        continue;
      }
      if (delimiter(static_cast<unsigned char>(ch)))
        fail(ErrorCode::INVALID, "Unexpected PDF content delimiter");
      const auto op = lexer.word();
      if (op == "BI" && !r.budget.limits.basicStructureOnly && args.empty() && !f.text.active) {
        inlineImage(lexer, f.state.graphics);
      } else {
        execute(op, args, local, f, depth);
      }
      args.clear();
    }
    if (!args.empty() || !f.stack.empty() || f.text.active || f.path.clipping || !f.path.contours.empty() ||
        f.markedDepth || f.compatibilityDepth) {
      fail(ErrorCode::UNSUPPORTED, "Unbalanced PDF content state");
    }
  }

private:
  const Resources &r;
  Page &page;
  Charge charge;
  FontCache &fonts;
  std::shared_ptr<std::set<const Object *>> forms;
  std::map<const Dictionary *, std::shared_ptr<const std::vector<Color>>> shadingTables;

  // Resource dictionaries are stable for this page compilation only.
  std::map<const Value *, ColorSpace> colorSpaces;

  ColorSpace namedColorSpace(const Dictionary &local, std::string_view name) {
    const auto &entry = resource(r, local, "ColorSpace", name);
    if (const auto it = colorSpaces.find(&entry); it != colorSpaces.end()) {
      return it->second;
    }
    auto selected = colorSpace(r, entry);
    r.budget.allocate(sizeof(ColorSpace) + 8 * sizeof(void *));
    colorSpaces.emplace(&entry, selected);
    return selected;
  }

  Letter lookup(const Dictionary &local, std::string_view name, std::string_view bytes) {
    const auto &dictionary = r.dictionary(resource(r, local, "Font", name));
    auto it = fonts.find(&dictionary);
    if (it == fonts.end()) {
      r.budget.allocate(256);
      it = fonts.emplace(&dictionary, loadFace(r, dictionary)).first;
    }
    return it->second(bytes);
  }

  void placeImage(Scan image, const Style &style) {
    checkMatrix(style.ctm);
    if (std::abs(style.ctm.a * style.ctm.d - style.ctm.b * style.ctm.c) < 1e-12) {
      fail(ErrorCode::UNSUPPORTED, "Degenerate image matrix");
    }
    r.budget.allocate(2 * (sizeof(Scan) + sizeof(Item)));
    page.scene.emplace_back(Placement{page.images.size(), style.ctm, style.clip, style.effects, style.fill});
    page.images.push_back(std::move(image));
  }

  void inlineImage(Lexer &lexer, const Style &style) {
    Dictionary fields;
    while (!lexer.take("ID")) {
      auto name = lexer.name();
      if (name == "Width") name = "W";
      if (name == "Height") name = "H";
      if (name == "BitsPerComponent") name = "BPC";
      if (name == "ImageMask") name = "IM";
      if (name == "ColorSpace") name = "CS";
      if (name != "W" && name != "H" && name != "BPC" && name != "IM" && name != "CS") {
        fail(ErrorCode::UNSUPPORTED, "Unsupported inline image parameter");
      }
      if (!fields.emplace(std::move(name), lexer.parse(0, false)).second) {
        fail(ErrorCode::INVALID, "Duplicate inline image parameter");
      }
    }

    Scan scan;
    scan.width = positive(required(fields, "W"));
    scan.height = positive(required(fields, "H"));
    if (const auto *mask = optional(fields, "IM")) {
      if (mask->kind != Kind::BOOLEAN) {
        fail(ErrorCode::INVALID, "Invalid inline image mask");
      }
      scan.stencil = mask->number != 0;
    }
    if (scan.stencil) {
      if (optional(fields, "CS")) {
        fail(ErrorCode::INVALID, "Inline stencil specifies a color space");
      }
      scan.components = 1;
    } else {
      const auto &cs = required(fields, "CS");
      if (named(cs, "CMYK") || named(cs, "DeviceCMYK")) {
        scan.components = 4;
      } else if (named(cs, "RGB") || named(cs, "DeviceRGB")) {
        scan.components = 3;
      } else if (named(cs, "G") || named(cs, "DeviceGray")) {
        scan.components = 1;
      } else {
        fail(ErrorCode::UNSUPPORTED, "Unsupported inline image color space");
      }
    }
    const auto *precision = optional(fields, "BPC");
    const auto bits = precision ? positive(*precision) : 1;
    if (bits != (scan.stencil ? 1u : 8u)) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported inline sample precision");
    }
    const auto count = byteCount(scan.width, scan.height, scan.components, r.budget.limits.maxDecodedBytes);
    const auto size = scan.stencil ? ((scan.width + 7) / 8) * scan.height : count;
    // Unfiltered data has an exact length. A binary EI sequence inside
    // the samples is not a terminator. Only consume the ID separator.
    auto &pos = lexer.position;
    const auto input = lexer.input;
    if (pos == input.size() || !space(static_cast<unsigned char>(input[pos]))) {
      fail(ErrorCode::INVALID, "Missing inline image separator");
    }
    pos += input.substr(pos).starts_with("\r\n") ? 2 : 1;
    if (size >= input.size() - pos || !space(static_cast<unsigned char>(input[pos + size]))) {
      fail(ErrorCode::INVALID, "Truncated inline image");
    }
    Resources local = r;
    local.bytes = {reinterpret_cast<const std::uint8_t *>(input.data() + pos), size};
    pos += size;
    if (!lexer.take("EI")) {
      fail(ErrorCode::INVALID, "Missing inline image terminator");
    }
    Object object;
    object.streamLength = size;
    r.budget.allocate(sizeof(std::vector<std::uint8_t>) + 64);
    scan.samples = std::make_shared<const std::vector<std::uint8_t>>(
        imageSamples(local, object, scan, static_cast<unsigned>(bits), 1));
    placeImage(std::move(scan), style);
  }

  void xobject(const Dictionary &local, const std::string &name, const State &parent, std::size_t depth) {
    const auto &object = r.stream(resource(r, local, "XObject", name));
    const auto &fields = object.value.dictionary;
    const auto &type = required(fields, "Subtype");
    if (named(type, "Image")) {
      placeImage(imageSource(r, object), parent.graphics);
      return;
    }
    if (!named(type, "Form"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF XObject");
    form(object, local, parent, depth);
  }

  void clipBox(Style &style, const std::array<double, 4> &box) {
    const auto &m = style.ctm;
    if ((m.a == 0 && m.d == 0) || (m.b == 0 && m.c == 0) || r.budget.limits.basicStructureOnly) {
      style.clip = formClip(m, box, style.clip);
    } else {
      Path boundary;
      const std::array rect{box[0], box[1], box[2] - box[0], box[3] - box[1]};
      pathOperator("re", rect, boundary, style, page.scene, charge);
      pathOperator("W", {}, boundary, style, page.scene, charge);
      pathOperator("n", {}, boundary, style, page.scene, charge);
    }
  }

  void form(const Object &object, const Dictionary &local, const State &parent, std::size_t depth) {
    const auto &fields = object.value.dictionary;
    keys(fields, {"Type", "Subtype", "FormType", "BBox", "Matrix", "Resources", "Length", "Filter", "Name", "Group",
                  "StructParents", "Metadata", "OPI"});
    if (const auto *opi = optional(fields, "OPI")) {
      // Render the embedded form. Never open external prepress artwork.
      if (r.budget.limits.basicStructureOnly || object.streamLength == 0) {
        fail(ErrorCode::UNSUPPORTED, "OPI requires an embedded form preview");
      }
      keys(r.dictionary(*opi), {"1.3", "2.0"});
    }
    if (const auto *group = optional(fields, "Group")) {
      const auto &g = r.dictionary(*group);
      keys(g, {"S", "CS", "I", "K", "Type"});
      if (!named(r.resolve(required(g, "S")), "Transparency")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF form group");
      }
      for (const auto key : {"I", "K"}) {
        if (const auto *v = optional(g, key); v && (v->kind != Kind::BOOLEAN || v->number != 0)) {
          fail(ErrorCode::UNSUPPORTED, "Isolated or knockout PDF groups are unsupported");
        }
      }
    }
    if (const auto *formType = optional(fields, "FormType"); formType && positive(*formType) != 1) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF form type");
    }
    if (!forms->insert(&object).second)
      fail(ErrorCode::INVALID, "Recursive PDF form");
    auto state = parent;
    auto &style = state.graphics;
    if (const auto *matrix = optional(fields, "Matrix")) {
      const auto m = numbers<6>(r, *matrix);
      style.ctm = style.ctm * Matrix{m[0], m[1], m[2], m[3], m[4], m[5]};
    }
    checkMatrix(style.ctm);
    clipBox(style, numbers<4>(r, required(fields, "BBox")));
    const auto *resources = optional(fields, "Resources");
    auto content = r.read(object);
    if (optional(fields, "Group")) {
      // A transparency group's alpha, blend mode and soft mask apply once to
      // its composited result. Its children start with ordinary opaque paint.
      r.budget.allocate(sizeof(Page) + sizeof(Item));
      auto nestedPage = std::make_shared<Page>();
      nestedPage->crop = page.crop;
      const auto effects = state.graphics.effects;
      const auto clip = state.graphics.clip;
      state.graphics.effects = {};
      state.graphics.strokeAlpha = 1;
      // A group has a separate paint surface but its text still belongs to
      // the surrounding page. Preserve line boundaries across nested forms.
      nestedPage->text.swap(page.text);
      Compiler nested(r, *nestedPage, fonts, forms);
      nested.run(resources ? r.dictionary(*resources) : local, std::move(state),
                 {reinterpret_cast<const char *>(content.data()), content.size()}, depth + 1);
      nestedPage->text.swap(page.text);
      page.scene.emplace_back(Group{std::move(nestedPage), clip, effects});
    } else {
      run(resources ? r.dictionary(*resources) : local, std::move(state),
          {reinterpret_cast<const char *>(content.data()), content.size()}, depth + 1);
    }
    forms->erase(&object);
  }

  void graphicsState(const Dictionary &local, const std::string &name, Frame &f, std::size_t depth) {
    const auto &dict = r.dictionary(resource(r, local, "ExtGState", name));
    keys(dict, {"Type", "LW", "LC", "LJ", "ML", "D",     "RI",   "OP", "op",  "OPM", "SA",   "SM",
                "AIS",  "TK", "BM", "CA", "ca", "SMask", "Name", "TR", "TR2", "BG2", "UCR2", "HT", "BG", "UCR"});
    // Black generation and undercolor removal are used for conversion
    // to printing inks. This renderer outputs RGB and does no such conversion.
    for (const auto key : {"BG", "UCR"}) {
      if (const auto *entry = optional(dict, key)) {
        if (r.budget.limits.basicStructureOnly ||
            !optional(functionDictionary(r, *entry), "FunctionType")) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported prepress separation function");
        }
      }
    }
    // A resource name is descriptive. Only identity transfer or the default
    // device transfer is meaningful on our uncalibrated RGB output.
    constexpr std::string_view defaults[] = {"Name", "TR", "TR2", "BG2", "UCR2", "HT"};
    for (const auto key : defaults) {
      if (const auto *entry = optional(dict, key)) {
        if (r.budget.limits.basicStructureOnly) {
          fail(ErrorCode::UNSUPPORTED, "Extended graphics state requires the native profile");
        }
        const auto &v = r.resolve(*entry);
        const bool nameOnly = key == "Name" && v.kind == Kind::NAME;
        const bool identity = (key == "TR" || key == "TR2") && named(v, "Identity");
        const bool deviceDefault = key != "Name" && key != "TR" && named(v, "Default");
        // Print screens have no rasterization step on continuous-tone RGB.
        // Leave spot functions and per-ink screens entirely unevaluated.
        if (key == "HT" && v.kind == Kind::DICTIONARY) {
          const auto &fields = v.dictionary;
          const auto &type = r.resolve(required(fields, "HalftoneType"));
          if (type.kind == Kind::NUMBER && (type.number == 1 || type.number == 5) &&
              !optional(fields, "TransferFunction")) {
            continue;
          }
        }
        if (!nameOnly && !identity && !deviceDefault) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF transfer, halftone or color separation");
        }
      }
    }
    auto &g = f.state.graphics;
    if (const auto *v = optional(dict, "D")) {
      const auto &array = r.resolve(*v);
      if (array.kind != Kind::ARRAY || array.array.size() != 2) {
        fail(ErrorCode::INVALID, "Invalid PDF graphics-state dash array");
      }
      TextOperand pattern;
      pattern.kind = TextOperand::Kind::ARRAY;
      for (const auto length : numberArray(r, array.array[0], 64)) {
        TextOperand entry;
        entry.kind = TextOperand::Kind::NUMBER;
        entry.number = length;
        pattern.array.push_back(std::move(entry));
      }
      TextOperand phase;
      phase.kind = TextOperand::Kind::NUMBER;
      phase.number = scalar(r, array.array[1]);
      const std::array args{std::move(pattern), std::move(phase)};
      dash(args, g);
    }
    if (const auto *v = optional(dict, "LW")) {
      const auto n = scalar(r, *v);
      pathOperator("w", std::span(&n, 1), f.path, g, page.scene, charge);
    }
    if (const auto *v = optional(dict, "LC")) {
      const auto n = scalar(r, *v);
      pathOperator("J", std::span(&n, 1), f.path, g, page.scene, charge);
    }
    if (const auto *v = optional(dict, "LJ")) {
      const auto n = scalar(r, *v);
      pathOperator("j", std::span(&n, 1), f.path, g, page.scene, charge);
    }
    if (const auto *v = optional(dict, "ML")) {
      const auto n = scalar(r, *v);
      pathOperator("M", std::span(&n, 1), f.path, g, page.scene, charge);
    }
    for (const auto key : {"CA", "ca"}) {
      if (const auto *v = optional(dict, key)) {
        const auto n = scalar(r, *v);
        if (n < 0 || n > 1) {
          fail(ErrorCode::INVALID, "PDF alpha is outside its unit range");
        }
        (key[0] == 'C' ? g.strokeAlpha : g.effects.alpha) = n;
      }
    }
    if (const auto *v = optional(dict, "BM")) {
      const auto &mode = r.resolve(*v);
      if (named(mode, "Normal") || named(mode, "Compatible")) {
        g.effects.multiply = false;
      } else if (named(mode, "Multiply")) {
        g.effects.multiply = true;
      } else {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF blend mode");
      }
    }
    if (const auto *v = optional(dict, "SMask")) {
      const auto &mask = r.resolve(*v);
      if (named(mask, "None")) {
        g.effects.mask.reset();
      } else {
        const auto &fields = r.dictionary(*v);
        keys(fields, {"Type", "S", "G", "BC", "TR"});
        const auto &subtype = r.resolve(required(fields, "S"));
        if (!named(subtype, "Luminosity")) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF soft mask subtype");
        }
        if (const auto *tr = optional(fields, "TR"); tr && !named(r.resolve(*tr), "Identity")) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF soft mask transfer");
        }
        const auto &form = r.stream(required(fields, "G"));
        auto maskPage = std::make_shared<Page>();
        r.budget.allocate(sizeof(Page) + sizeof(SoftMask));
        maskPage->crop = page.crop;
        State state;
        state.graphics.ctm = g.ctm;
        state.graphics.clip = page.crop;
        Compiler nested(r, *maskPage, fonts, forms);
        nested.form(form, local, state, depth + 1);
        auto result = std::make_shared<SoftMask>();
        result->page = std::move(maskPage);
        result->luminosity = true;
        if (const auto *backdrop = optional(fields, "BC")) {
          auto components = numberArray(r, *backdrop, 4);
          result->backdrop = deviceColor(components);
        }
        g.effects.mask = std::move(result);
      }
    }
  }

  void shading(const Dictionary &local, const std::string &name, const Style &style) {
    const auto &fields = r.dictionary(resource(r, local, "Shading", name));
    keys(fields,
         {"ShadingType", "ColorSpace", "Coords", "Domain", "Function", "Extend", "AntiAlias", "BBox", "Background"});
    const auto type = positive(r.resolve(required(fields, "ShadingType")));
    if (type != 2 && type != 3) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF shading type");
    }
    Shading result;
    result.clip = style.clip;
    result.transform = style.ctm;
    result.radial = type == 3;
    result.effects = style.effects;
    auto coordinates = numberArray(r, required(fields, "Coords"), 6);
    if (coordinates.size() != (result.radial ? 6 : 4) ||
        (result.radial && (coordinates[2] < 0 || coordinates[5] < 0))) {
      fail(ErrorCode::INVALID, "Invalid PDF shading coordinates");
    }
    std::copy(coordinates.begin(), coordinates.end(), result.coordinates.begin());
    if (const auto *extend = optional(fields, "Extend")) {
      const auto &v = r.resolve(*extend);
      if (v.kind != Kind::ARRAY || v.array.size() != 2 || v.array[0].kind != Kind::BOOLEAN ||
          v.array[1].kind != Kind::BOOLEAN) {
        fail(ErrorCode::INVALID, "Invalid PDF shading extension flags");
      }
      result.extendStart = v.array[0].number != 0;
      result.extendEnd = v.array[1].number != 0;
    }
    auto domain =
      optional(fields, "Domain") ? numberArray(r, *optional(fields, "Domain"), 2) : std::vector<double>{0, 1};
    if (domain.size() != 2 || domain[0] >= domain[1]) {
      fail(ErrorCode::INVALID, "Invalid PDF shading domain");
    }
    if (const auto *bbox = optional(fields, "BBox")) {
      Style clipped;
      clipped.ctm = style.ctm;
      clipped.clip = style.clip;
      clipped.effects = style.effects;
      clipBox(clipped, numbers<4>(r, *bbox));
      result.clip = clipped.clip;
      result.effects = std::move(clipped.effects);
    }
    const auto color = colorSpace(r, required(fields, "ColorSpace"));
    if (const auto *background = optional(fields, "Background")) {
      result.background = colorValue(color, numberArray(r, *background, 4));
    }
    r.budget.allocate(2 * sizeof(Item));
    auto found = shadingTables.find(&fields);
    if (found == shadingTables.end()) {
      r.budget.allocate(1024 * sizeof(Color) + sizeof(std::vector<Color>) + 8 * sizeof(void *));
      auto table = std::make_shared<std::vector<Color>>();
      table->reserve(1024);
      const auto function = compileFunction(r, required(fields, "Function"));
      for (unsigned i = 0; i < 1024; ++i) {
        auto values = function.evaluate(domain[0] + (domain[1] - domain[0]) * i / 1023, r.budget);
        table->push_back(colorValue(color, values));
      }
      found = shadingTables.emplace(&fields, std::move(table)).first;
    }
    result.colors = found->second;
    page.scene.emplace_back(std::move(result));
  }

  void dash(std::span<const TextOperand> args, Style &style) {
    if (args.size() != 2 || args[0].kind != TextOperand::Kind::ARRAY || args[1].kind != TextOperand::Kind::NUMBER ||
        args[0].array.size() > 64 || args[1].number < 0) {
      fail(ErrorCode::INVALID, "Invalid PDF dash operands");
    }
    std::vector<double> pattern;
    double total{};
    for (const auto &v : args[0].array) {
      if (v.kind != TextOperand::Kind::NUMBER || !std::isfinite(v.number) || v.number < 0 || v.number > 1e8) {
        fail(ErrorCode::INVALID, "Invalid PDF dash length");
      }
      total += v.number;
      pattern.push_back(v.number);
    }
    if (!pattern.empty() && total == 0) {
      fail(ErrorCode::INVALID, "PDF dash lengths cannot all be zero");
    }
    r.budget.allocate(pattern.size() * sizeof(double));
    style.dash = std::move(pattern);
    style.dashPhase = args[1].number;
  }

  void tileFill(Frame &frame, std::string_view op, std::size_t depth) {
    const auto *tile = frame.state.pattern;
    if (!tile || frame.path.clipping || !frame.pageCoordinates || forms->contains(tile)) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported nested or clipping PDF pattern fill");
    }

    const auto &fields = tile->value.dictionary;
    keys(fields, {"Type", "PatternType", "PaintType", "TilingType", "BBox", "XStep", "YStep",
                  "Resources", "Matrix", "Length", "Filter"});
    if (positive(r.resolve(required(fields, "PatternType"))) != 1 ||
        positive(r.resolve(required(fields, "PaintType"))) != 1 ||
        positive(r.resolve(required(fields, "TilingType"))) > 3) {
      fail(ErrorCode::UNSUPPORTED, "Expected a colored PDF tiling pattern");
    }

    Matrix grid;
    if (const auto *matrix = optional(fields, "Matrix")) {
      const auto m = numbers<6>(r, *matrix);
      grid = {m[0], m[1], m[2], m[3], m[4], m[5]};
    }

    const auto box = numbers<4>(r, required(fields, "BBox"));
    const auto dx = std::abs(scalar(r, required(fields, "XStep"))) * grid.a;
    const auto dy = std::abs(scalar(r, required(fields, "YStep"))) * grid.d;
    if (grid.b != 0 || grid.c != 0 || !(dx > 0 && dy > 0) || !std::isfinite(dx) || !std::isfinite(dy) ||
        box[0] >= box[2] || box[1] >= box[3]) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF tile geometry");
    }

    State cell;
    cell.graphics.clip = frame.state.graphics.clip;
    cell.graphics.effects = frame.state.graphics.effects;
    pathOperator(op == "f*" ? "W*" : "W", {}, frame.path, cell.graphics, page.scene, charge);
    pathOperator("n", {}, frame.path, cell.graphics, page.scene, charge);
    const auto clip = cell.graphics.clip;
    if (clip.left >= clip.right || clip.bottom >= clip.top) {
      return;
    }

    // The pattern matrix is relative to the default page coordinate system.
    // Select only cells whose transformed bounding box can touch the fill.
    const auto low = grid.map({box[0], box[1]}), high = grid.map({box[2], box[3]});
    const auto index = [](double value) {
      constexpr double MAX_TILE_INDEX = 1e9;
      if (!std::isfinite(value) || std::abs(value) > MAX_TILE_INDEX) {
        fail(ErrorCode::LIMIT, "PDF pattern index out of range");
      }

      return static_cast<std::int64_t>(value);
    };
    const auto firstX = index(std::floor((clip.left - high.x) / dx)) + 1;
    const auto firstY = index(std::floor((clip.bottom - high.y) / dy)) + 1;
    const auto endX = index(std::ceil((clip.right - low.x) / dx));
    const auto endY = index(std::ceil((clip.top - low.y) / dy));
    const auto &resources = r.dictionary(required(fields, "Resources"));
    const auto bytes = r.read(*tile);
    if (firstX >= endX || firstY >= endY || bytes.empty()) {
      return;
    }

    const std::string_view commands(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    const auto columns = static_cast<std::size_t>(endX - firstX);
    const auto rows = static_cast<std::size_t>(endY - firstY);
    if (columns > r.budget.limits.maxWorkUnits / rows) {
      fail(ErrorCode::LIMIT, "Too many PDF pattern cells");
    }
    r.budget.charge(columns * rows);
    forms->insert(tile);
    for (auto y = firstY; y < endY; ++y) {
      for (auto x = firstX; x < endX; ++x) {
        auto &transform = cell.graphics.ctm;
        transform = grid;
        transform.e += double(x) * dx;
        transform.f += double(y) * dy;
        checkMatrix(transform);
        cell.graphics.clip = formClip(transform, box, clip);
        run(resources, cell, commands, depth + 1);
      }
    }
    forms->erase(tile);
  }

  void execute(std::string_view op, std::span<const TextOperand> args, const Dictionary &local, Frame &f,
               std::size_t depth) {
    auto &state = f.state;
    auto &graphics = state.graphics;
    if (op == "BDC" || op == "BMC" || op == "EMC" || op == "MP" || op == "DP") {
      const auto count = op == "EMC" ? 0u : (op == "BMC" || op == "MP" ? 1u : 2u);
      if (args.size() != count || (count && args[0].kind != TextOperand::Kind::NAME) ||
          (count == 2 && args[1].kind != TextOperand::Kind::NAME && args[1].kind != TextOperand::Kind::DICTIONARY)) {
        fail(ErrorCode::INVALID, "Invalid marked PDF content operands");
      }
      if (op == "EMC") {
        if (!f.markedDepth) {
          fail(ErrorCode::INVALID, "Unbalanced marked PDF content");
        }
        --f.markedDepth;
      } else if (op == "BDC" || op == "BMC") {
        if (++f.markedDepth > r.budget.limits.maxDepth) {
          fail(ErrorCode::LIMIT, "PDF marked content depth exceeded");
        }
      }

      return;
    }
    if (op == "BX" || op == "EX") {
      if (!args.empty() || (op == "EX" && !f.compatibilityDepth)) {
        fail(ErrorCode::INVALID, "Invalid PDF compatibility section");
      }
      if (op == "BX" && ++f.compatibilityDepth > r.budget.limits.maxDepth) {
        fail(ErrorCode::LIMIT, "PDF compatibility depth exceeded");
      }
      if (op == "EX") {
        --f.compatibilityDepth;
      }

      return;
    }
    if (op == "gs" || op == "sh" || op == "CS" || op == "cs") {
      if (args.size() != 1 || args[0].kind != TextOperand::Kind::NAME) {
        fail(ErrorCode::INVALID, "Invalid PDF resource operator");
      }
      if (op == "gs") {
        graphicsState(local, args[0].text, f, depth);
      } else if (op == "sh") {
        shading(local, args[0].text, graphics);
      } else {
        if (op == "cs") {
          state.pattern = nullptr;
          state.patternSpace = args[0].text == "Pattern" && !r.budget.limits.basicStructureOnly;
          if (state.patternSpace) {
            return;
          }
        }
        Value direct;
        direct.kind = Kind::NAME;
        direct.text = args[0].text;
        if (op == "cs" && !r.budget.limits.basicStructureOnly && !direct.text.starts_with("Device")) {
          const auto &space = r.resolve(resource(r, local, "ColorSpace", direct.text));
          if (space.kind == Kind::ARRAY && space.array.size() == 1 && named(r.resolve(space.array[0]), "Pattern")) {
            state.patternSpace = true;
            return;
          }
        }
        auto selected = direct.text.starts_with("Device") ? colorSpace(r, direct) : namedColorSpace(local, direct.text);
        std::array<double, 4> initial{};
        if (selected.process[0]) {
          initial.fill(1);
        } else if (selected.palette && !selected.indexed) {
          // Separation and single-colorant DeviceN start at full tint.
          initial[0] = 1;
        } else if (selected.components == 4) {
          initial[3] = 1;
        }
        (op == "CS" ? graphics.stroke : graphics.fill) =
          colorValue(selected, std::span(initial).first(selected.components));
        (op == "CS" ? state.strokeSpace : state.fillSpace) = std::move(selected);
      }

      return;
    }
    if (state.patternSpace) {
      if (op == "scn") {
        if (args.size() != 1 || args.front().kind != TextOperand::Kind::NAME) {
          fail(ErrorCode::UNSUPPORTED, "Expected a colored PDF pattern name");
        }
        state.pattern = &r.stream(resource(r, local, "Pattern", args.front().text));
        return;
      }
      if ((op == "f" || op == "F" || op == "f*") && args.empty() && !f.text.active) {
        tileFill(f, op, depth);
        return;
      }
      if (op == "sc" || op == "B" || op == "b" || op == "B*" || op == "b*" || op == "Do" ||
          op == "Tj" || op == "TJ" || op == "'" || op == "\"" || op == "f" || op == "F" || op == "f*") {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF pattern operation");
      }
      if (op == "rg" || op == "g" || op == "k") {
        state.patternSpace = false;
        state.pattern = nullptr;
      }
    }
    if (op == "sc" || op == "SC" || op == "scn" || op == "SCN") {
      std::array<double, 4> components{};
      if (args.size() > components.size()) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF color operands");
      }
      for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i].kind != TextOperand::Kind::NUMBER) {
          fail(ErrorCode::INVALID, "Invalid PDF color operand");
        }
        components[i] = args[i].number;
      }
      const bool stroke = op[0] == 'S';
      (stroke ? graphics.stroke : graphics.fill) =
        colorValue(stroke ? state.strokeSpace : state.fillSpace, std::span(components).first(args.size()));

      return;
    }
    if (op == "d") {
      dash(args, graphics);

      return;
    }
    if (op == "ri" || op == "i") {
      if (args.size() != 1 ||
          (op == "ri" ? args[0].kind != TextOperand::Kind::NAME : args[0].kind != TextOperand::Kind::NUMBER)) {
        fail(ErrorCode::INVALID, "Invalid PDF rendering intent or flatness");
      }

      return;
    }
    if (op == "q" || op == "Q") {
      if (!args.empty())
        fail(ErrorCode::INVALID, "Unexpected graphics state operands");
      if (op == "q") {
        if (f.stack.size() >= r.budget.limits.maxDepth)
          fail(ErrorCode::LIMIT, "PDF graphics stack exhausted");
        r.budget.allocate(sizeof(State) * 2 + state.text.font.size() + 2 * state.graphics.dash.size() * sizeof(double));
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
    if (textOperator(op, args, f.text, state.text, graphics, find, page.scene, page.text, charge)) {
      // Text clipping accumulates glyphs for the entire text object and
      // intersects the current graphics state only at ET.
      if (op == "ET" && f.text.pendingClip) {
        f.text.pendingClip->previous = graphics.effects.path;
        graphics.effects.path = std::move(f.text.pendingClip);
      }
      return;
    }
    const bool lineStyle = !r.budget.limits.basicStructureOnly && (op == "M" || op == "J" || op == "j");
    if (f.text.active && !lineStyle && op != "rg" && op != "RG" && op != "g" && op != "G" && op != "k" && op != "K" && op != "w") {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF text object command");
    }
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
    if (op == "rg" || op == "RG" || op == "g" || op == "G" || op == "k" || op == "K") {
      const ColorSpace selected{op == "rg" || op == "RG" ? 3u : op == "k" || op == "K" ? 4u : 1u};
      (op == "RG" || op == "G" || op == "K" ? state.strokeSpace : state.fillSpace) = selected;
    }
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
