#include "core/notes/markdown_doc.h"

#include "md4c.h"

#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lume::notes {
namespace {

constexpr std::size_t kNone = static_cast<std::size_t>(-1);

void AppendUtf8(std::string& out, char32_t codePoint) {
    if (codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)) codePoint = 0xfffd;
    if (codePoint < 0x80) out.push_back(static_cast<char>(codePoint));
    else if (codePoint < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else if (codePoint < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    }
}

void AppendEntity(std::string& out, std::string_view entity) {
    if (entity.size() < 3 || entity.front() != '&' || entity.back() != ';') {
        out.append(entity);
        return;
    }
    const auto body = entity.substr(1, entity.size() - 2);
    if (body == "amp") out.push_back('&');
    else if (body == "lt") out.push_back('<');
    else if (body == "gt") out.push_back('>');
    else if (body == "quot") out.push_back('"');
    else if (body == "apos") out.push_back('\'');
    else if (body == "nbsp") AppendUtf8(out, 0xa0);
    else if (!body.empty() && body.front() == '#') {
        unsigned long code = 0;
        const char* digits = body.data() + 1;
        if (body.size() > 1 && (body[1] == 'x' || body[1] == 'X')) {
            digits = body.data() + 2;
            code = std::strtoul(digits, nullptr, 16);
        } else {
            code = std::strtoul(digits, nullptr, 10);
        }
        AppendUtf8(out, static_cast<char32_t>(code));
    } else {
        out.append(entity);
    }
}

std::string AttributeText(const MD_ATTRIBUTE& attribute) {
    if (!attribute.text || attribute.size == 0) return {};
    return std::string(attribute.text, attribute.text + attribute.size);
}

bool ListItem(BlockKind kind) {
    return kind == BlockKind::BulletListItem || kind == BlockKind::OrderedListItem ||
        kind == BlockKind::TaskListItem;
}

struct Builder {
    std::vector<Block> blocks;
    std::vector<BlockKind> lists;
    std::vector<SpanKind> marks;
    std::string linkHref;
    int quoteDepth = 0;
    std::size_t current = kNone;

    void Close() { current = kNone; }

    Block& Open(BlockKind kind) {
        Close();
        blocks.push_back(Block{});
        blocks.back().kind = kind;
        current = blocks.size() - 1;
        return blocks.back();
    }

    Block& Current() {
        if (current == kNone) Open(quoteDepth > 0 ? BlockKind::Quote : BlockKind::Paragraph);
        return blocks[current];
    }

    bool InsideListItem() const {
        return current != kNone && ListItem(blocks[current].kind);
    }

    SpanKind Active(std::string& href) const {
        href.clear();
        SpanKind kind = SpanKind::Text;
        for (const auto mark : marks) {
            if (mark == SpanKind::Link) {
                kind = SpanKind::Link;
                href = linkHref;
            } else if (mark == SpanKind::InlineCode) {
                kind = SpanKind::InlineCode;
            } else if (kind != SpanKind::Link && kind != SpanKind::InlineCode) {
                kind = mark;
            }
        }
        return kind;
    }

    void Append(std::string_view bytes) {
        if (bytes.empty()) return;
        std::string href;
        const SpanKind kind = Active(href);
        Block& block = Current();
        if (!block.spans.empty() && block.spans.back().kind == kind && block.spans.back().href == href) {
            block.spans.back().text.append(bytes);
            return;
        }
        Span span;
        span.kind = kind;
        span.text.assign(bytes.begin(), bytes.end());
        span.href = std::move(href);
        block.spans.push_back(std::move(span));
    }

    int Enter(MD_BLOCKTYPE type, void* detail) {
        switch (type) {
        case MD_BLOCK_DOC:
            break;
        case MD_BLOCK_QUOTE:
            ++quoteDepth;
            break;
        case MD_BLOCK_UL:
            lists.push_back(BlockKind::BulletListItem);
            break;
        case MD_BLOCK_OL:
            lists.push_back(BlockKind::OrderedListItem);
            break;
        case MD_BLOCK_LI: {
            const auto* item = static_cast<const MD_BLOCK_LI_DETAIL*>(detail);
            BlockKind kind = lists.empty() ? BlockKind::BulletListItem : lists.back();
            bool checked = false;
            if (item && item->is_task) {
                kind = BlockKind::TaskListItem;
                checked = item->task_mark == 'x' || item->task_mark == 'X';
            }
            Open(kind).checked = checked;
            break;
        }
        case MD_BLOCK_HR:
            Open(BlockKind::ThematicBreak);
            Close();
            break;
        case MD_BLOCK_H: {
            unsigned level = 1;
            if (detail) level = static_cast<const MD_BLOCK_H_DETAIL*>(detail)->level;
            if (level < 1) level = 1;
            if (level > 6) level = 6;
            const auto kind = static_cast<BlockKind>(
                static_cast<int>(BlockKind::Heading1) + static_cast<int>(level - 1));
            Open(kind);
            break;
        }
        case MD_BLOCK_CODE: {
            Block& block = Open(BlockKind::CodeBlock);
            if (detail) {
                const auto* code = static_cast<const MD_BLOCK_CODE_DETAIL*>(detail);
                block.info = AttributeText(code->lang);
                if (block.info.empty()) block.info = AttributeText(code->info);
            }
            break;
        }
        case MD_BLOCK_P:
            if (InsideListItem()) {
                if (!blocks[current].spans.empty()) Append("\n");
            } else {
                Open(quoteDepth > 0 ? BlockKind::Quote : BlockKind::Paragraph);
            }
            break;
        case MD_BLOCK_HTML:
            Open(quoteDepth > 0 ? BlockKind::Quote : BlockKind::Paragraph);
            break;
        case MD_BLOCK_TABLE:
        case MD_BLOCK_THEAD:
        case MD_BLOCK_TBODY:
        case MD_BLOCK_TR:
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            if (current == kNone) Open(BlockKind::Paragraph);
            break;
        default:
            break;
        }
        return 0;
    }

    int Leave(MD_BLOCKTYPE type, void* detail) {
        (void)detail;
        switch (type) {
        case MD_BLOCK_QUOTE:
            if (quoteDepth > 0) --quoteDepth;
            if (current != kNone && blocks[current].kind == BlockKind::Quote) Close();
            break;
        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            if (!lists.empty()) lists.pop_back();
            break;
        case MD_BLOCK_LI:
        case MD_BLOCK_H:
        case MD_BLOCK_HTML:
            Close();
            break;
        case MD_BLOCK_CODE:
            if (current != kNone && !blocks[current].spans.empty()) {
                auto& text = blocks[current].spans.back().text;
                if (!text.empty() && text.back() == '\n') text.pop_back();
            }
            Close();
            break;
        case MD_BLOCK_P:
            if (!InsideListItem()) Close();
            break;
        default:
            break;
        }
        return 0;
    }

    int EnterSpan(MD_SPANTYPE type, void* detail) {
        switch (type) {
        case MD_SPAN_EM:
            marks.push_back(SpanKind::Italic);
            break;
        case MD_SPAN_STRONG:
            marks.push_back(SpanKind::Bold);
            break;
        case MD_SPAN_DEL:
            marks.push_back(SpanKind::Strike);
            break;
        case MD_SPAN_CODE:
            marks.push_back(SpanKind::InlineCode);
            break;
        case MD_SPAN_A:
            marks.push_back(SpanKind::Link);
            if (detail) linkHref = AttributeText(static_cast<const MD_SPAN_A_DETAIL*>(detail)->href);
            break;
        default:
            break;
        }
        return 0;
    }

    int LeaveSpan(MD_SPANTYPE type, void* detail) {
        (void)detail;
        switch (type) {
        case MD_SPAN_EM:
        case MD_SPAN_STRONG:
        case MD_SPAN_DEL:
        case MD_SPAN_CODE:
        case MD_SPAN_A:
            if (!marks.empty()) marks.pop_back();
            if (type == MD_SPAN_A) linkHref.clear();
            break;
        default:
            break;
        }
        return 0;
    }

    int Text(MD_TEXTTYPE type, const MD_CHAR* bytes, MD_SIZE size) {
        const std::string_view view(bytes ? bytes : "", bytes ? static_cast<std::size_t>(size) : 0);
        switch (type) {
        case MD_TEXT_NORMAL:
        case MD_TEXT_CODE:
        case MD_TEXT_HTML:
        case MD_TEXT_LATEXMATH:
            Append(view);
            break;
        case MD_TEXT_BR:
            Append("\n");
            break;
        case MD_TEXT_SOFTBR:
            Append(" ");
            break;
        case MD_TEXT_NULLCHAR:
            Append("\xef\xbf\xbd");
            break;
        case MD_TEXT_ENTITY: {
            std::string decoded;
            AppendEntity(decoded, view);
            Append(decoded);
            break;
        }
        default:
            break;
        }
        return 0;
    }
};

int EnterBlock(MD_BLOCKTYPE type, void* detail, void* userdata) {
    return static_cast<Builder*>(userdata)->Enter(type, detail);
}
int LeaveBlock(MD_BLOCKTYPE type, void* detail, void* userdata) {
    return static_cast<Builder*>(userdata)->Leave(type, detail);
}
int EnterSpan(MD_SPANTYPE type, void* detail, void* userdata) {
    return static_cast<Builder*>(userdata)->EnterSpan(type, detail);
}
int LeaveSpan(MD_SPANTYPE type, void* detail, void* userdata) {
    return static_cast<Builder*>(userdata)->LeaveSpan(type, detail);
}
int Text(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata) {
    return static_cast<Builder*>(userdata)->Text(type, text, size);
}

}  // namespace

MarkdownDoc MarkdownDoc::Parse(std::string_view utf8) {
    Builder builder;
    MD_PARSER parser{};
    parser.abi_version = 0;
    parser.flags = MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS;
    parser.enter_block = EnterBlock;
    parser.leave_block = LeaveBlock;
    parser.enter_span = EnterSpan;
    parser.leave_span = LeaveSpan;
    parser.text = Text;
    parser.debug_log = nullptr;
    parser.syntax = nullptr;
    MarkdownDoc document;
    const int result = md_parse(utf8.data(), static_cast<MD_SIZE>(utf8.size()), &parser, &builder);
    document.ok_ = result == 0;
    document.blocks_ = std::move(builder.blocks);
    return document;
}

}  // namespace lume::notes
