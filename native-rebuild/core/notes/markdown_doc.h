#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace lume::notes {

enum class BlockKind {
    Heading1,
    Heading2,
    Heading3,
    Heading4,
    Heading5,
    Heading6,
    Paragraph,
    BulletListItem,
    OrderedListItem,
    TaskListItem,
    CodeBlock,
    Quote,
    ThematicBreak
};

enum class SpanKind { Text, Bold, Italic, Strike, InlineCode, Link };

struct Span {
    SpanKind kind = SpanKind::Text;
    std::string text;
    std::string href;
};

struct Block {
    BlockKind kind = BlockKind::Paragraph;
    bool checked = false;
    std::string info;
    std::vector<Span> spans;
};

// In-memory Markdown document for a notes renderer. No HTML or DOM is produced.
class MarkdownDoc {
public:
    static MarkdownDoc Parse(std::string_view utf8);
    const std::vector<Block>& Blocks() const noexcept { return blocks_; }
    bool Ok() const noexcept { return ok_; }

private:
    std::vector<Block> blocks_;
    bool ok_ = false;
};

}  // namespace lume::notes
