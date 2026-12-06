#include "core/notes/markdown_doc.h"
#include "core/ui/zh_convert.h"

#include <iostream>
#include <string>

namespace {
int g_failures = 0;

void Expect(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

std::string Flat(const lume::notes::Block& block) {
    std::string text;
    for (const auto& span : block.spans) text += span.text;
    return text;
}

const char* KindName(lume::notes::BlockKind kind) {
    switch (kind) {
    case lume::notes::BlockKind::Heading1: return "h1";
    case lume::notes::BlockKind::Heading2: return "h2";
    case lume::notes::BlockKind::Heading3: return "h3";
    case lume::notes::BlockKind::Heading4: return "h4";
    case lume::notes::BlockKind::Heading5: return "h5";
    case lume::notes::BlockKind::Heading6: return "h6";
    case lume::notes::BlockKind::Paragraph: return "p";
    case lume::notes::BlockKind::BulletListItem: return "ul";
    case lume::notes::BlockKind::OrderedListItem: return "ol";
    case lume::notes::BlockKind::TaskListItem: return "task";
    case lume::notes::BlockKind::CodeBlock: return "code";
    case lume::notes::BlockKind::Quote: return "quote";
    case lume::notes::BlockKind::ThematicBreak: return "hr";
    }
    return "?";
}

void Dump(const lume::notes::MarkdownDoc& document) {
    const auto& blocks = document.Blocks();
    std::cerr << "blocks " << blocks.size() << " ok " << document.Ok() << '\n';
    for (const auto& block : blocks) {
        std::cerr << KindName(block.kind) << " checked=" << block.checked << " info=" << block.info
                  << " text=[" << Flat(block) << "]";
        for (const auto& span : block.spans) {
            std::cerr << " {" << static_cast<int>(span.kind) << ":" << span.text;
            if (!span.href.empty()) std::cerr << " -> " << span.href;
            std::cerr << "}";
        }
        std::cerr << '\n';
    }
}

void TestMarkdown() {
    const char* source =
        "# Title\n"
        "\n"
        "Hello **bold** *italic* ~~gone~~ `code` [link](https://lume.test/a) &amp; x.\n"
        "\n"
        "- bullet\n"
        "- [x] done\n"
        "- [ ] todo\n"
        "\n"
        "1. first\n"
        "\n"
        "> quote\n"
        "\n"
        "---\n"
        "\n"
        "```cpp\n"
        "int x;\n"
        "```\n"
        "# 便签\n";
    const auto document = lume::notes::MarkdownDoc::Parse(source);
    const auto& blocks = document.Blocks();
    const bool shape = document.Ok() && blocks.size() == 10 &&
        blocks[0].kind == lume::notes::BlockKind::Heading1 && Flat(blocks[0]) == "Title" &&
        blocks[1].kind == lume::notes::BlockKind::Paragraph &&
        blocks[2].kind == lume::notes::BlockKind::BulletListItem && Flat(blocks[2]) == "bullet" &&
        blocks[3].kind == lume::notes::BlockKind::TaskListItem && blocks[3].checked && Flat(blocks[3]) == "done" &&
        blocks[4].kind == lume::notes::BlockKind::TaskListItem && !blocks[4].checked && Flat(blocks[4]) == "todo" &&
        blocks[5].kind == lume::notes::BlockKind::OrderedListItem && Flat(blocks[5]) == "first" &&
        blocks[6].kind == lume::notes::BlockKind::Quote && Flat(blocks[6]) == "quote" &&
        blocks[7].kind == lume::notes::BlockKind::ThematicBreak && blocks[7].spans.empty() &&
        blocks[8].kind == lume::notes::BlockKind::CodeBlock && blocks[8].info == "cpp" && Flat(blocks[8]) == "int x;" &&
        blocks[9].kind == lume::notes::BlockKind::Heading1 && Flat(blocks[9]) == "便签";
    if (!shape) Dump(document);
    Expect(shape, "markdown blocks keep headings, lists, quote, code and a rule");
    if (blocks.size() > 1) {
        const auto& spans = blocks[1].spans;
        const bool rich = spans.size() == 11 &&
            spans[0].kind == lume::notes::SpanKind::Text && spans[0].text == "Hello " &&
            spans[1].kind == lume::notes::SpanKind::Bold && spans[1].text == "bold" &&
            spans[3].kind == lume::notes::SpanKind::Italic && spans[3].text == "italic" &&
            spans[5].kind == lume::notes::SpanKind::Strike && spans[5].text == "gone" &&
            spans[7].kind == lume::notes::SpanKind::InlineCode && spans[7].text == "code" &&
            spans[9].kind == lume::notes::SpanKind::Link && spans[9].text == "link" &&
            spans[9].href == "https://lume.test/a" &&
            spans[10].kind == lume::notes::SpanKind::Text && spans[10].text == " & x.";
        if (!rich) Dump(document);
        Expect(rich, "paragraph spans keep emphasis, code, link and an entity");
    } else {
        Expect(false, "paragraph spans keep emphasis, code, link and an entity");
    }
    Expect(lume::notes::MarkdownDoc::Parse("").Ok(), "an empty note parses");
    Expect(lume::notes::MarkdownDoc::Parse("").Blocks().empty(), "an empty note has no blocks");
}

void TestTraditional() {
    Expect(lume::ui::ToTraditional(L"").empty(), "empty traditional conversion stays empty");
    Expect(lume::ui::ToTraditional(L"ABC-123") == L"ABC-123", "ascii is unchanged");
    Expect(lume::ui::ToTraditional(L"中国") == L"中國", "single characters convert");
    Expect(lume::ui::ToTraditional(L"软件") == L"軟件", "software converts by character");
    Expect(lume::ui::ToTraditional(L"时钟") == L"時鐘", "clock uses the phrase table");
    Expect(lume::ui::ToTraditional(L"复制") == L"複製", "copy uses the phrase table");
    Expect(lume::ui::ToTraditional(L"启动") == L"啟動", "start applies the Taiwan variant");
    Expect(lume::ui::ToTraditional(L"里") == L"裡", "li uses the Taiwan form");
    Expect(lume::ui::ToTraditional(L"万") == L"萬", "a single wan converts");
    Expect(lume::ui::ToTraditional(L"万历") == L"萬曆", "the longer wanli phrase wins");
    Expect(lume::ui::ToTraditional(L"万俟") == L"万俟", "the name keeps its shorter exception");
    Expect(lume::ui::ToTraditional(L"请复制 ABC") == L"請複製 ABC", "mixed text keeps ascii");
}
}  // namespace

int RunMarkdownOpenccTests() {
    g_failures = 0;
    TestMarkdown();
    TestTraditional();
    return g_failures == 0 ? 0 : 1;
}

#ifdef LUME_MARKDOWN_OPENCC_STANDALONE
int main() {
    const int result = RunMarkdownOpenccTests();
    if (result == 0) std::cout << "markdown-opencc tests passed\n";
    return result;
}
#endif
