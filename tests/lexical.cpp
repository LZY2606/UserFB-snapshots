// Task tests for the pausable lexical scan + C++ raw string support in TextEditor.
// Registered with task_support/check.h and driven by task_support/driver.c.
#include "task_support/check.h"

#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>
#include <functional>

#include "imgui.h"

// Inspect TextEditor internals (generation tags, Glyph flags, palette) exactly like
// task_support/baseline.cpp does with STARTING_POINT.
#define private public
#include "TextEditor.h"
#undef private

using TE = TextEditor;
using PI = TextEditor::PaletteIndex;
using LP = TextEditor::LexicalProgress;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void DrainWork(TE& e, size_t budget, int maxCalls = 2000000)
{
	for (int g = 0; g < maxCalls; ++g)
	{
		LP p = e.ProcessLexicalWork(budget);
		if (p.done)
			return;
		if (p.consumedBytes == 0)
			return;
	}
	std::fprintf(stderr, "DrainWork: guard exhausted (budget=%zu)\n", budget);
}

static std::vector<std::vector<PI>> CollectColors(TE& e)
{
	std::vector<std::vector<PI>> out((size_t)e.GetTotalLines());
	for (int l = 0; l < e.GetTotalLines(); ++l)
	{
		int n = (int)e.mLines[l].size();	// one Glyph per UTF-8 byte
		out[l].resize((size_t)n);
		for (int i = 0; i < n; ++i)
			out[l][i] = e.GetLexicalColor(l, i);
	}
	return out;
}

static bool ColorsEqual(const std::vector<std::vector<PI>>& a,
                       const std::vector<std::vector<PI>>& b)
{
	if (a.size() != b.size())
		return false;
	for (size_t l = 0; l < a.size(); ++l)
	{
		if (a[l].size() != b[l].size())
			return false;
		for (size_t i = 0; i < a[l].size(); ++i)
		{
			if (a[l][i] != b[l][i])
			{
				std::fprintf(stderr, "color mismatch line=%zu byte=%zu ref=%d got=%d\n",
				            l, i, (int)b[l][i], (int)a[l][i]);
				return false;
			}
		}
	}
	return true;
}

static bool AllLinesCurrent(TE& e)
{
	for (int l = 0; l < e.GetTotalLines(); ++l)
		if (!e.IsLineColorCurrent(l))
			return false;
	return true;
}

// Round-trip text without the trailing '\n' that the legacy GetText(0,size) coordinate
// range appends after the last physical line.
static std::string JoinTextLines(TE& e)
{
	std::vector<std::string> lines = e.GetTextLines();
	std::string out;
	for (size_t i = 0; i < lines.size(); ++i)
	{
		if (i)
			out.push_back('\n');
		out += lines[i];
	}
	return out;
}

static bool RangeHasColor(TE& e, int line, int from, int to, PI expected)
{
	for (int i = from; i < to; ++i)
	{
		if (i < 0 || i >= (int)e.mLines[line].size())
			return false;
		if (e.GetLexicalColor(line, i) != expected)
			return false;
	}
	return true;
}

static int CountDrawVerticesWithColor(ImU32 color)
{
	ImDrawData* dd = ImGui::GetDrawData();
	if (!dd)
		return 0;
	int count = 0;
	for (int c = 0; c < dd->CmdListsCount; ++c)
	{
		const ImDrawList* list = dd->CmdLists[c];
		for (int v = 0; v < list->VtxBuffer.Size; ++v)
			if (list->VtxBuffer[v].col == color)
				++count;
	}
	return count;
}

struct ImGuiSession
{
	ImGuiSession()
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1000.0f, 700.0f);
		io.DeltaTime = 1.0f / 60.0f;
		unsigned char* pixels = nullptr;
		int w = 0, h = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
		// The context's initial frame aggregates an empty draw list in this headless
		// setup; render a throwaway frame so every test frame below has valid draw data.
		ImGui::NewFrame();
		ImGui::Render();
	}
	~ImGuiSession() { ImGui::DestroyContext(); }
};

static void RenderOneFrame(TE& e)
{
	ImGui::NewFrame();
	ImGui::Begin("LexicalTestWindow", nullptr, ImGuiWindowFlags_NoSavedSettings);
	e.Render("LexicalCode", ImVec2(720.0f, 420.0f));
	ImGui::End();
	ImGui::Render();
}

static TE MakeCppEditor(const std::string& text)
{
	TE e;
	e.SetLanguageDefinition(TE::LanguageDefinition::CPlusPlus());
	e.SetText(text);
	return e;
}

// Canonical task fixture: a C++ raw string whose body contains quotes and fake comments.
static const char* const kRawFixture =
	"auto text = R\"tag(a \" /* fake\n"
	"still )tag\";\n"
	"int number = 7;";

// ---------------------------------------------------------------------------
// GROUP raw : C++ raw string recognition and lexical categories
// ---------------------------------------------------------------------------

static int raw_basic_fixture()
{
	TE e = MakeCppEditor(kRawFixture);
	DrainWork(e, 4096);

	TASK_CHECK(e.GetTotalLines() == 3);
	TASK_CHECK(AllLinesCurrent(e));

	std::vector<std::string> lines = e.GetTextLines();
	TASK_CHECK(lines[0] == "auto text = R\"tag(a \" /* fake");
	TASK_CHECK(lines[1] == "still )tag\";");
	TASK_CHECK(lines[2] == "int number = 7;");

	const int rPos = (int)lines[0].find("R\"tag");
	TASK_CHECK(rPos == 12);
	const int fakeSlash = (int)lines[0].find("/*");
	TASK_CHECK(fakeSlash == 22);
	// The whole opener + raw content of line 0 is String, including the embedded
	// quote and the fake /* marker.
	TASK_CHECK(RangeHasColor(e, 0, rPos, (int)lines[0].size(), PI::String));
	TASK_CHECK(e.GetLexicalColor(0, fakeSlash) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, fakeSlash + 1) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, (int)lines[0].find('"', rPos + 1) + 0) == PI::String);

	// Line 1 stays raw up to and including the terminating quote; the trailing ';'
	// is ordinary code (Punctuation).
	const int closeQuote = (int)lines[1].find(")tag\"") + 4;
	TASK_CHECK(closeQuote == 10);
	TASK_CHECK(RangeHasColor(e, 1, 0, closeQuote + 1, PI::String));
	TASK_CHECK(e.GetLexicalColor(1, closeQuote) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, closeQuote + 1) == PI::Punctuation);

	// Line 2 is real C++ again: keyword / identifier / number, no comment leak.
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(2, 1) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(2, 2) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(2, (int)lines[2].find('7')) == PI::Number);
	TASK_CHECK(e.GetLexicalColor(2, 0) != PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(2, 0) != PI::Comment);

	// A completed generation keeps reporting completion with zero consumed bytes.
	LP again = e.ProcessLexicalWork(4096);
	TASK_CHECK(again.consumedBytes == 0);
	TASK_CHECK(again.done);
	TASK_CHECK(again.firstPendingLine == -1);
	return 0;
}

static int raw_empty_delimiter()
{
	const std::string doc =
		"auto s = R\"(a \"q\" /* x */ b)\";\n"
		"int z = 0;";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);

	std::vector<std::string> lines = e.GetTextLines();
	const int rPos = (int)lines[0].find("R\"(");
	const int closeQuote = (int)lines[0].find(")\""); // empty delimiter terminator
	TASK_CHECK(rPos == 9);
	TASK_CHECK(closeQuote >= 0);
	TASK_CHECK(RangeHasColor(e, 0, rPos, closeQuote + 2, PI::String));
	const int fake = (int)lines[0].find("/*");
	TASK_CHECK(fake > rPos);
	TASK_CHECK(e.GetLexicalColor(0, fake) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, fake + 1) == PI::String);
	// The semicolon after the closing quote is code.
	TASK_CHECK(e.GetLexicalColor(0, closeQuote + 2) == PI::Punctuation);
	// Following line is normal code.
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(1, (int)lines[1].find('0')) == PI::Number);
	return 0;
}

static int raw_sixteen_byte_delimiter()
{
	const std::string d16 = "ABCDEFGHIJKLMNOP"; // exactly 16 ASCII bytes
	TASK_CHECK(d16.size() == 16);
	const std::string doc =
		"auto s = R\"" + d16 + "(content \"q\" /* f */)" + d16 + "\";\n"
		"int ok = 1;";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);

	std::vector<std::string> lines = e.GetTextLines();
	const int rPos = (int)lines[0].find("R\"" + d16 + "(");
	TASK_CHECK(rPos == 9);
	const int closeSeq = (int)lines[0].rfind(")" + d16 + "\"");
	TASK_CHECK(closeSeq >= 0);
	const int closeQuote = closeSeq + 1 + (int)d16.size();
	TASK_CHECK(RangeHasColor(e, 0, rPos, closeQuote + 1, PI::String));
	TASK_CHECK(e.GetLexicalColor(0, closeQuote) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, closeQuote + 1) == PI::Punctuation);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);

	// A 17-byte delimiter is illegal: the opener falls back to ordinary C++ rules,
	// so the R prefix is tokenized as an ordinary identifier.
	const std::string d17 = "ABCDEFGHIJKLMNOPQ";
	const std::string bad =
		"auto t = R\"" + d17 + "(x)" + d17 + "\";";
	TE e2 = MakeCppEditor(bad);
	DrainWork(e2, 4096);
	std::vector<std::string> l2 = e2.GetTextLines();
	const int r2 = (int)l2[0].find("R\"");
	TASK_CHECK(r2 >= 0);
	TASK_CHECK(e2.GetLexicalColor(0, r2) == PI::Identifier);
	return 0;
}

static int raw_illegal_opener_fallback()
{
	// A space inside the delimiter invalidates the raw opener; the /* ... */ is then
	// recognized by the ordinary block-comment scanning.
	const std::string doc = "R\"bad delim(/* real comment */)bad delim\"";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);
	std::vector<std::string> lines = e.GetTextLines();
	const int cStart = (int)lines[0].find("/*");
	const int cEnd = (int)lines[0].find("*/");
	TASK_CHECK(cStart >= 0 && cEnd > cStart);
	TASK_CHECK(e.GetLexicalColor(0, cStart) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(0, cStart + 1) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(0, cEnd) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(0, cEnd + 1) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(0, cStart + 3) == PI::MultiLineComment);

	// A delimiter containing ')' is likewise illegal.
	const std::string doc2 = "R\"a)b(/* c */)a)b\"";
	TE e2 = MakeCppEditor(doc2);
	DrainWork(e2, 4096);
	std::vector<std::string> l2 = e2.GetTextLines();
	const int s2 = (int)l2[0].find("/*");
	const int e2end = (int)l2[0].find("*/");
	TASK_CHECK(s2 >= 0);
	TASK_CHECK(e2.GetLexicalColor(0, s2) == PI::MultiLineComment);
	TASK_CHECK(e2.GetLexicalColor(0, e2end + 1) == PI::MultiLineComment);
	return 0;
}

static int raw_prefix_variants_and_boundary()
{
	const char* prefixes[] = { "R", "u8R", "uR", "UR", "LR" };
	for (const char* pfx : prefixes)
	{
		std::string doc = std::string("auto v = ") + pfx + "\"tag(body /* x */)tag\";\nint q = 0;";
		TE e = MakeCppEditor(doc);
		DrainWork(e, 4096);
		std::vector<std::string> lines = e.GetTextLines();
		const int p = (int)lines[0].find(std::string(" ") + pfx + "\"");
		const int p0 = p + 1;	// first byte of the prefix
		TASK_CHECK(p >= 0);
		TASK_CHECK(e.GetLexicalColor(0, p0) == PI::String);
		// Last prefix byte (R) and opening quote are String as well.
		TASK_CHECK(e.GetLexicalColor(0, p0 + (int)std::strlen(pfx)) == PI::String); // opening '"'
		const int closeQ = (int)lines[0].find(")tag\"") + 4;
		TASK_CHECK(e.GetLexicalColor(0, closeQ) == PI::String);
		TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);
	}

	// Prefix immediately preceded by an identifier character is not a raw prefix.
	{
		const std::string doc = "int x = fooR\"tag(abc)tag\";";
		TE e = MakeCppEditor(doc);
		DrainWork(e, 4096);
		std::vector<std::string> lines = e.GetTextLines();
		const int r = (int)lines[0].find("fooR");
		TASK_CHECK(r >= 0);
		TASK_CHECK(e.GetLexicalColor(0, r + 3) == PI::Identifier); // the R belongs to fooR
	}

	// Lowercase r is not a C++ raw prefix.
	{
		const std::string doc = "auto v = r\"tag(x)tag\";";
		TE e = MakeCppEditor(doc);
		DrainWork(e, 4096);
		std::vector<std::string> lines = e.GetTextLines();
		const int r = (int)lines[0].find(" r");
		TASK_CHECK(r >= 0);
		TASK_CHECK(e.GetLexicalColor(0, r + 1) == PI::Identifier);
	}

	// u8"..." is an ordinary UTF-8 string prefix, not a raw string.
	{
		const std::string doc = "auto s = u8\"hello\";";
		TE e = MakeCppEditor(doc);
		DrainWork(e, 4096);
		std::vector<std::string> lines = e.GetTextLines();
		const int u = (int)lines[0].find("u8");
		TASK_CHECK(u >= 0);
		TASK_CHECK(e.GetLexicalColor(0, u) == PI::Identifier);
		TASK_CHECK(e.GetLexicalColor(0, u + 1) == PI::Identifier);
		const int q = (int)lines[0].find('"', u);
		TASK_CHECK(e.GetLexicalColor(0, q) == PI::String);
		TASK_CHECK(e.GetLexicalColor(0, (int)lines[0].size() - 2) == PI::String); // closing quote
	}
	return 0;
}

static int raw_similar_terminators()
{
	const std::string doc =
		"auto s = R\"tag(\n"
		"decoy )taga\" and )tagx\"\n"
		"decoy )Tag\" and )tag \n"
		"real )tag\"\n"
		"int after = 42;";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);
	TASK_CHECK(e.GetTotalLines() == 5);
	const int rawStartLine0 = (int)e.GetTextLines()[0].find("R\"tag(");
	TASK_CHECK(rawStartLine0 == 9);
	// Line 0 is code up to the raw prefix; from R onward it is raw String.
	TASK_CHECK(RangeHasColor(e, 0, rawStartLine0, (int)e.mLines[0].size(), PI::String));
	// Lines 1-2 are entirely raw body (decoys must not close the literal).
	for (int l = 1; l < 3; ++l)
		TASK_CHECK(RangeHasColor(e, l, 0, (int)e.mLines[l].size(), PI::String));
	// Line 3 closes at the exact )tag"; every byte up to the quote is raw.
	std::vector<std::string> lines = e.GetTextLines();
	const int closeQ = (int)lines[3].find(")tag\"") + 4;
	TASK_CHECK(closeQ == (int)lines[3].size() - 1); // line is exactly "real )tag\""
	TASK_CHECK(RangeHasColor(e, 3, 0, closeQ + 1, PI::String));
	// Line 4 is normal code after the exact terminator.
	TASK_CHECK(e.GetLexicalColor(4, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(4, (int)lines[4].find("42")) == PI::Number);
	for (int l = 0; l < 5; ++l)
		for (int i = 0; i < (int)e.mLines[l].size(); ++i)
			TASK_CHECK(e.GetLexicalColor(l, i) != PI::Comment &&
			           e.GetLexicalColor(l, i) != PI::MultiLineComment);

	// Empty delimiter: a ')x"' decoy does not close; the exact ')"' does.
	const std::string doc2 = "R\"(a)x\"b)\"\nint done = 1;";
	TE e2 = MakeCppEditor(doc2);
	DrainWork(e2, 4096);
	std::vector<std::string> l2 = e2.GetTextLines();
	const int realClose = (int)l2[0].rfind(")\""); // index of the closing ')'
	TASK_CHECK(realClose == (int)l2[0].size() - 2);
	TASK_CHECK(RangeHasColor(e2, 0, 0, realClose + 2, PI::String)); // through closing quote
	TASK_CHECK(e2.GetLexicalColor(1, 0) == PI::Keyword);
	return 0;
}

static int raw_utf8_content_and_comments()
{
	const std::string doc =
		"// \xE4\xB8\xAD\xE6\x96\x87\xE8\xA1\x8C\xE6\xB3\xA8\n" // // 中文行注释
		"auto s = R\"u(\xE4\xB8\xAD\xE6\x96\x87 \"\xE5\xBC\x95\xE5\x8F\xB7"
		" /* \xE5\x81\x87\xE6\xB3\xA8 */ \xF0\x9F\x98\x80 )u\";\n"
		"int value = 3; // \xE5\xB0\xBE\xE9\x83\xA8\xE6\xB3\xA8\xE9\x87\x8A"; // 尾部注释
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);
	std::vector<std::string> lines = e.GetTextLines();
	TASK_CHECK(lines.size() == 3);

	// Line 0 is a full-line comment including all UTF-8 continuation bytes.
	const int zh0 = (int)lines[0].find("\xE4\xB8\xAD");
	TASK_CHECK(zh0 == 3); // after "// "
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(0, zh0) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(0, zh0 + 1) == PI::Comment); // UTF-8 continuation byte
	TASK_CHECK(e.GetLexicalColor(0, (int)lines[0].size() - 1) == PI::Comment);

	// Raw line: UTF-8 bytes, embedded quote and fake markers are all String.
	const int zh1 = (int)lines[1].find("\xE4\xB8\xAD");
	TASK_CHECK(zh1 > 0);
	TASK_CHECK(e.GetLexicalColor(1, zh1) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, zh1 + 1) == PI::String);
	const int emoji = (int)lines[1].find("\xF0\x9F\x98\x80");
	TASK_CHECK(emoji > 0);
	TASK_CHECK(e.GetLexicalColor(1, emoji) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, emoji + 3) == PI::String); // last emoji byte
	const int fake = (int)lines[1].find("/*");
	TASK_CHECK(e.GetLexicalColor(1, fake) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, fake + 1) == PI::String);
	const int closeQ = (int)lines[1].find(")u\"") + 2;
	TASK_CHECK(e.GetLexicalColor(1, closeQ) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, closeQ + 1) == PI::Punctuation); // ';'

	// Line 2: code then a UTF-8 trailing line comment.
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);
	const int slash = (int)lines[2].find("//");
	TASK_CHECK(slash > 0);
	TASK_CHECK(e.GetLexicalColor(2, slash) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(2, slash + 1) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(2, (int)lines[2].size() - 1) == PI::Comment);
	const int num3 = (int)lines[2].find('3');
	TASK_CHECK(e.GetLexicalColor(2, num3) == PI::Number);
	return 0;
}

static int raw_unclosed_runs_to_eof()
{
	const std::string doc =
		"auto s = R\"tag(line one \"q\" /* fake */\n"
		"line two /* more fake\n"
		"int looks_like_code = 1;"; // no closing delimiter anywhere
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);
	TASK_CHECK(e.GetTotalLines() == 3);
	TASK_CHECK(AllLinesCurrent(e));
	const int r0 = (int)e.GetTextLines()[0].find("R\"tag(");
	TASK_CHECK(r0 == 9);
	TASK_CHECK(RangeHasColor(e, 0, r0, (int)e.mLines[0].size(), PI::String));
	for (int l = 1; l < 3; ++l)
	{
		TASK_CHECK(RangeHasColor(e, l, 0, (int)e.mLines[l].size(), PI::String));
	}
	return 0;
}

static int raw_other_languages_disable_rule()
{
	// HLSL uses the same // and /* */ markers but must not apply C++ raw rules.
	TE e;
	e.SetLanguageDefinition(TE::LanguageDefinition::HLSL());
	e.SetText("auto t = R\"tag(a /* b */)tag\";\n// hlsl line\n/* hlsl block */\n");
	DrainWork(e, 4096);
	std::vector<std::string> lines = e.GetTextLines();
	const int r = (int)lines[0].find('R');
	TASK_CHECK(r >= 0);
	// The R prefix is ordinary identifier token coloring, not RawString.
	TASK_CHECK(e.GetLexicalColor(0, r) == PI::Identifier);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(2, (int)lines[2].size() - 3) == PI::MultiLineComment);

	// Lua block markers "--[[" / "]]" keep working with the scheduler.
	e.SetLanguageDefinition(TE::LanguageDefinition::Lua());
	e.SetText("-- lua line\n--[[ lua block\nstill block ]]\nlocal x = 1;");
	DrainWork(e, 4096);
	lines = e.GetTextLines();
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(1, 3) == PI::MultiLineComment); // second '[' of --[[
	const int close = (int)lines[2].find("]]");
	TASK_CHECK(close >= 0);
	TASK_CHECK(e.GetLexicalColor(2, close) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(2, close + 1) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(3, 0) == PI::Keyword); // local
	TASK_CHECK(e.GetLexicalColor(3, (int)lines[3].find('1')) == PI::Number);

	// Switching back to C++ re-enables raw rules and starts a fresh generation.
	e.SetLanguageDefinition(TE::LanguageDefinition::CPlusPlus());
	e.SetText(kRawFixture);
	TASK_CHECK(!e.IsLineColorCurrent(0));
	DrainWork(e, 4096);
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(e.GetLexicalColor(0, 12) == PI::String); // R of R"tag
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);
	return 0;
}

// ---------------------------------------------------------------------------
// GROUP incremental : pausable budgets, generations, edits, undo/redo
// ---------------------------------------------------------------------------

static int inc_api_contract()
{
	TE e = MakeCppEditor("int x;");
	// Fresh generation has not published anything yet.
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);
	bool threwRange = false;
	try { (void)e.GetLexicalColor(0, 999); }
	catch (const std::out_of_range&) { threwRange = true; }
	TASK_CHECK(threwRange);
	bool threwLine = false;
	try { (void)e.GetLexicalColor(5, 0); }
	catch (const std::out_of_range&) { threwLine = true; }
	TASK_CHECK(threwLine);

	e.SetLexicalByteBudget(123);
	TASK_CHECK(e.GetLexicalByteBudget() == 123);

	LP zero = e.ProcessLexicalWork(0);
	TASK_CHECK(zero.consumedBytes == 0);
	TASK_CHECK(!zero.done);
	TASK_CHECK(zero.firstPendingLine == 0);
	TASK_CHECK(e.mLexLine == 0 && e.mLexIndex == 0); // 0 budget advances nothing

	DrainWork(e, 4096);
	TASK_CHECK(e.IsLineColorCurrent(0));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Keyword);
	LP done = e.ProcessLexicalWork(4096);
	TASK_CHECK(done.consumedBytes == 0 && done.done && done.firstPendingLine == -1);
	return 0;
}

static int inc_chunked_budgets_identical()
{
	const std::string docs[] = {
		kRawFixture,
		"/* comment\ncontinued */\nint value = 7;\n// trailing line\n",
		R"d3(auto a = "he said \"hi\"";
char c = '\'';
// comment continuation \
continued comment text
int y = 2;)d3",
		R"d4(auto s = R"(a "q" /* x */ b)";
auto t = R"ABCDEFGHIJKLMNOP(\xE4\xB8\xAD /* )ABCDEFGHIJKLMNOP";
)d4"
	};

	for (const std::string& doc : docs)
	{
		TE ref = MakeCppEditor(doc);
		DrainWork(ref, std::numeric_limits<size_t>::max());
		std::vector<std::vector<PI>> expected = CollectColors(ref);
		TASK_CHECK(AllLinesCurrent(ref));

		const size_t budgets[] = { 1, 2, 3, 7, 64, 4096 };
		for (size_t budget : budgets)
		{
			TE e = MakeCppEditor(doc);
			int calls = 0;
			while (true)
			{
				LP p = e.ProcessLexicalWork(budget);
				TASK_CHECK(p.consumedBytes <= budget);
				++calls;
				if (p.done)
					break;
				TASK_CHECK(p.consumedBytes > 0 || budget == 0);
				TASK_CHECK(calls < 2000000);
			}
			TASK_CHECK(AllLinesCurrent(e));
			std::vector<std::vector<PI>> got = CollectColors(e);
			TASK_CHECK(ColorsEqual(got, expected));
		}
	}
	return 0;
}

static int inc_terminator_split_by_budget()
{
	TE e = MakeCppEditor("R\"t(abc)t\"");
	// The terminator ")t\"" starts at byte 7; a budget of 8 stops right after ')'
	// while the partial close match is held in the scanner state.
	LP p1 = e.ProcessLexicalWork(8);
	TASK_CHECK(p1.consumedBytes == 8);
	TASK_CHECK(!p1.done);
	TASK_CHECK(p1.firstPendingLine == 0);
	TASK_CHECK(!e.IsLineColorCurrent(0));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);
	TASK_CHECK(e.mLexRawCloseMatch == 1); // matched ')'
	TASK_CHECK((int)e.mLexState == (int)TE::LexState::RawString);

	LP p2 = e.ProcessLexicalWork(1); // consumes 't'
	TASK_CHECK(p2.consumedBytes == 1);
	TASK_CHECK(!p2.done);
	TASK_CHECK(e.mLexRawCloseMatch == 2);

	LP p3 = e.ProcessLexicalWork(1); // consumes the closing '"'
	TASK_CHECK(p3.consumedBytes == 1);
	TASK_CHECK(p3.done);
	TASK_CHECK(p3.firstPendingLine == -1);
	TASK_CHECK(e.mLexState == TE::LexState::Normal);
	TASK_CHECK(RangeHasColor(e, 0, 0, (int)e.mLines[0].size(), PI::String));
	return 0;
}

static int inc_thousands_lines_first_byte()
{
	std::string doc;
	for (int i = 0; i < 3000; ++i)
	{
		if (i % 500 == 0)
			doc += "// marker comment line " + std::to_string(i) + "\n";
		else
			doc += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
	}
	TE e = MakeCppEditor(doc);

	LP first = e.ProcessLexicalWork(1);
	TASK_CHECK(first.consumedBytes == 1);
	TASK_CHECK(!first.done);
	TASK_CHECK(first.firstPendingLine == 0);
	for (int l = 0; l < e.GetTotalLines(); ++l)
		TASK_CHECK(!e.IsLineColorCurrent(l));

	LP zero = e.ProcessLexicalWork(0);
	TASK_CHECK(zero.consumedBytes == 0 && !zero.done);
	TASK_CHECK(e.mLexLine == 0 && e.mLexIndex == 1);

	DrainWork(e, 1);
	TASK_CHECK(AllLinesCurrent(e));
	LP extra = e.ProcessLexicalWork(1);
	TASK_CHECK(extra.consumedBytes == 0);
	TASK_CHECK(extra.done);
	TASK_CHECK(extra.firstPendingLine == -1);

	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Comment); // line 0 is a marker comment
	TASK_CHECK(e.GetLexicalColor(500, 0) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);  // first code line
	TASK_CHECK(e.GetLexicalColor(2999, 0) == PI::Keyword);
	return 0;
}

static int inc_long_raw_line_not_one_frame()
{
	std::string line0 = "auto s = R\"x(";
	line0 += std::string(6000, 'A');
	line0 += " /* fake \" quote */ ";
	line0 += std::string(2000, 'B');
	line0 += ")x\";";
	TASK_CHECK(line0.size() > 4096);
	const std::string doc = line0 + "\nint after = 42;";
	TE e = MakeCppEditor(doc);

	LP p = e.ProcessLexicalWork(4096);
	TASK_CHECK(p.consumedBytes == 4096);
	TASK_CHECK(!p.done);
	TASK_CHECK(p.firstPendingLine == 0);
	TASK_CHECK(!e.IsLineColorCurrent(0));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);

	int calls = 1;
	while (!p.done)
	{
		p = e.ProcessLexicalWork(4096);
		TASK_CHECK(p.consumedBytes <= 4096);
		++calls;
		TASK_CHECK(calls < 100);
	}
	TASK_CHECK(calls > 1); // the long raw line cannot be finished in the first budgeted call
	TASK_CHECK(AllLinesCurrent(e));

	std::vector<std::string> lines = e.GetTextLines();
	const int fake = (int)lines[0].find("/*");
	const int closeQ = (int)lines[0].rfind(")x\"") + 2;
	TASK_CHECK(fake > 4096); // the fake marker sits beyond the first budget window
	TASK_CHECK(RangeHasColor(e, 0, 9, closeQ + 1, PI::String)); // from R of R"x
	TASK_CHECK(e.GetLexicalColor(0, fake) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, fake + 1) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, closeQ) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(1, (int)lines[1].find("42")) == PI::Number);
	return 0;
}

static int inc_last_line_edit_restarts_from_zero()
{
	const std::string doc =
		"int first = 1;\n"
		"/* block\n   comment */\n"
		"auto r = R\"z(abc)z\";\n"
		"int middle = 2;\n"
		"int last = 3;";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);
	TASK_CHECK(AllLinesCurrent(e));
	const uint64_t genBefore = e.mLexGenerationId;

	std::vector<std::string> lines = e.GetTextLines();
	const int lastLine = (int)lines.size() - 1;
	TASK_CHECK(lastLine == 5);
	TASK_CHECK(lines[lastLine] == "int last = 3;");
	e.SetCursorPosition(TE::Coordinates(lastLine, (int)lines[lastLine].size()));
	e.InsertText(" // tail");
	TASK_CHECK(e.mLexGenerationId == genBefore + 1);
	TASK_CHECK(!e.IsLineColorCurrent(0)); // previous generation's marks must not survive
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);

	LP p = e.ProcessLexicalWork(1);
	TASK_CHECK(!p.done && p.firstPendingLine == 0);
	DrainWork(e, 64);
	TASK_CHECK(AllLinesCurrent(e));

	lines = e.GetTextLines();
	TASK_CHECK(lines[lastLine] == "int last = 3; // tail");
	const int slash = (int)lines[lastLine].find("//");
	TASK_CHECK(slash == 14);
	TASK_CHECK(e.GetLexicalColor(lastLine, slash) == PI::Comment);
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(2, (int)lines[2].find("*/") + 1) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(3, 9) == PI::String); // R of R"z on the raw line
	TASK_CHECK(e.GetLexicalColor(4, 0) == PI::Keyword); // untouched middle line
	return 0;
}

static int inc_edit_during_scan_discards_old_state()
{
	std::string longRaw = "auto s = R\"x(" + std::string(3000, 'A') + ")x\";";
	const std::string doc = longRaw + "\nint a = 1;\nint b = 2;\nint c = 3;";
	TE e = MakeCppEditor(doc);

	// Advance into the middle of the long raw string: the old generation holds an
	// active raw state and delimiter.
	LP p = e.ProcessLexicalWork(500);
	TASK_CHECK(!p.done);
	TASK_CHECK(e.mLexState == TE::LexState::RawString);
	TASK_CHECK(e.mLexRawDelim == "x");

	// Edit a separated line while the generation is unfinished: this must void the
	// partial generation and reset every scanner cursor / partial match.
	e.SetCursorPosition(TE::Coordinates(2, 0));
	e.InsertText("/* inserted */");
	TASK_CHECK(e.mLexLine == 0 && e.mLexIndex == 0);
	TASK_CHECK(e.mLexState == TE::LexState::Normal);
	TASK_CHECK(!e.mLexProbeActive);
	TASK_CHECK(e.mLexRawCloseMatch == 0);
	TASK_CHECK(e.mLexRawDelim.empty());
	TASK_CHECK(!e.IsLineColorCurrent(0));

	const std::string finalText = JoinTextLines(e);
	TE ref = MakeCppEditor(finalText);
	DrainWork(ref, std::numeric_limits<size_t>::max());
	DrainWork(e, 33);
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(ColorsEqual(CollectColors(e), CollectColors(ref)));

	std::vector<std::string> lines = e.GetTextLines();
	const int ins = (int)lines[2].find("/* inserted */");
	TASK_CHECK(ins == 0);
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::MultiLineComment);
	TASK_CHECK(e.GetLexicalColor(2, (int)lines[2].find("*/") + 1) == PI::MultiLineComment);
	return 0;
}

static int inc_insert_delete_newlines_two_regions()
{
	const std::string doc =
		"auto a = 1;\n"
		"auto s = R\"x(aaa\n"
		"bbb /* fake */ ccc)x\";\n"
		"int keep1 = 1;\n"
		"int keep2 = 2;\n"
		"int keep3 = 3;";
	TE e = MakeCppEditor(doc);
	DrainWork(e, 4096);

	// Dirty region A: split the first line at the space after '='.
	e.SetCursorPosition(TE::Coordinates(0, 8));
	e.InsertText("\n");
	TASK_CHECK(e.GetTotalLines() == 7);
	std::vector<std::string> lines = e.GetTextLines();
	TASK_CHECK(lines[0] == "auto a =");
	TASK_CHECK(lines[1] == " 1;");

	// Dirty region B: merge the last line into the one above with Backspace at col 0.
	e.SetCursorPosition(TE::Coordinates(6, 0));
	e.Backspace();
	TASK_CHECK(e.GetTotalLines() == 6);
	lines = e.GetTextLines();
	TASK_CHECK(lines[5] == "int keep2 = 2;int keep3 = 3;");
	TASK_CHECK(lines[2] == "auto s = R\"x(aaa");
	TASK_CHECK(lines[3] == "bbb /* fake */ ccc)x\";");

	DrainWork(e, 5);
	TASK_CHECK(AllLinesCurrent(e));

	// Raw region (now lines 2-3) still colors correctly despite the structural edits.
	const int rawStart = (int)lines[2].find("R\"x(");
	TASK_CHECK(rawStart == 9);
	TASK_CHECK(RangeHasColor(e, 2, rawStart, (int)e.mLines[2].size(), PI::String));
	const int fake = (int)lines[3].find("/*");
	TASK_CHECK(e.GetLexicalColor(3, fake) == PI::String);
	const int closeQ = (int)lines[3].find(")x\"") + 2; // index of the closing quote
	TASK_CHECK(e.GetLexicalColor(3, closeQ) == PI::String);
	// Line 3 is raw body up to and including the closing quote; the trailing ';' is code.
	TASK_CHECK(RangeHasColor(e, 3, 0, closeQ + 1, PI::String));
	TASK_CHECK(e.GetLexicalColor(3, closeQ + 1) == PI::Punctuation);

	// Merged line contains two real keywords.
	const int secondInt = (int)lines[5].find("int keep3");
	TASK_CHECK(secondInt == 14);
	TASK_CHECK(e.GetLexicalColor(5, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(5, secondInt) == PI::Keyword);

	// The incrementally rebuilt colors match a clean rebuild of the final text.
	TE ref = MakeCppEditor(JoinTextLines(e));
	DrainWork(ref, std::numeric_limits<size_t>::max());
	TASK_CHECK(ColorsEqual(CollectColors(e), CollectColors(ref)));
	return 0;
}

static int inc_undo_redo_terminator()
{
	TE e = MakeCppEditor(kRawFixture);
	DrainWork(e, 13);
	TASK_CHECK(AllLinesCurrent(e));
	std::vector<std::string> lines = e.GetTextLines();
	const int quoteCol = (int)lines[1].find(")tag\"") + 4; // the raw closing quote
	TASK_CHECK(quoteCol == 10);

	// Delete the closing delimiter quote with a real editor Delete at the cursor.
	e.SetCursorPosition(TE::Coordinates(1, quoteCol));
	e.Delete();
	TASK_CHECK(e.CanUndo());
	TASK_CHECK(e.GetTextLines()[1] == "still )tag;");
	DrainWork(e, 13);
	TASK_CHECK(AllLinesCurrent(e));
	// With the terminator gone the raw string runs to EOF: line 2 is now String,
	// and no old keyword coloring survives on it.
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, (int)e.mLines[1].size() - 1) == PI::String);

	// Undo restores the terminator and starts a fresh generation.
	TASK_CHECK(e.CanUndo());
	e.Undo();
	TASK_CHECK(e.GetTextLines()[1] == "still )tag\";");
	DrainWork(e, 13);
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(e.GetLexicalColor(1, quoteCol) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, quoteCol + 1) == PI::Punctuation); // ';'
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);

	// Redo deletes it again.
	TASK_CHECK(e.CanRedo());
	e.Redo();
	TASK_CHECK(e.GetTextLines()[1] == "still )tag;");
	DrainWork(e, 13);
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::String);

	// Undo again returns to the original text and correct colors.
	e.Undo();
	DrainWork(e, 13);
	TASK_CHECK(JoinTextLines(e) == kRawFixture);
	TASK_CHECK(e.GetLexicalColor(0, 12) == PI::String);
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);
	return 0;
}

// ---------------------------------------------------------------------------
// GROUP frames : real ImGui context + continuous Render
// ---------------------------------------------------------------------------

static int frames_stale_comment_hidden_while_incomplete()
{
	ImGuiSession session;
	TE e;
	e.SetLanguageDefinition(TE::LanguageDefinition::CPlusPlus());
	e.SetText("/* old block comment spans\n"
	          "two lines */\n"
	          "int value = 7;");
	DrainWork(e, 4096);
	RenderOneFrame(e); // prime the headless frame pipeline (the first content frame can have empty draw data)
	RenderOneFrame(e); // second frame carries the published generation 1 colors
	const ImU32 commentCol = e.mPalette[(int)PI::MultiLineComment];
	const ImU32 lineCommentCol = e.mPalette[(int)PI::Comment];
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) > 0);

	// In-place edit on the last line keeps the old Glyph comment flags/colors on
	// the untouched comment lines, but starts a new generation from line 0.
	e.SetCursorPosition(TE::Coordinates(2, 0));
	e.InsertText("x");
	TASK_CHECK(!e.IsLineColorCurrent(0));
	e.SetLexicalByteBudget(1);
	RenderOneFrame(e); // exactly one budgeted byte of the new generation

	TASK_CHECK(!e.IsLineColorCurrent(0));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);
	// The frame must not draw any stale comment color from the previous generation.
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) == 0);
	TASK_CHECK(CountDrawVerticesWithColor(lineCommentCol) == 0);
	// Default-colored editor text is still drawn.
	TASK_CHECK(CountDrawVerticesWithColor(e.mPalette[(int)PI::Default]) > 0);

	// Drain the new generation through the scheduler and render again.
	e.SetLexicalByteBudget(4096);
	DrainWork(e, 4096);
	RenderOneFrame(e);
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::MultiLineComment);
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) > 0);
	// The edited line re-tokenizes correctly: inserting 'x' at column 0 merges with
	// "int" into the single identifier token "xint" under the new generation.
	std::vector<std::string> lines = e.GetTextLines();
	TASK_CHECK(lines[2] == "xint value = 7;");
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Identifier);
	TASK_CHECK(e.GetLexicalColor(2, 1) == PI::Identifier);
	TASK_CHECK(e.GetLexicalColor(2, 3) == PI::Identifier);
	TASK_CHECK(e.GetLexicalColor(2, 13) == PI::Number); // the 7
	return 0;
}

static int frames_long_raw_multiframe()
{
	ImGuiSession session;
	TE e = MakeCppEditor(std::string("auto s = R\"x(") + std::string(2000, 'A') +
	                     " /* fake \" */ " + std::string(800, 'B') + ")x\";\nint after = 42;");
	e.SetLexicalByteBudget(256);

	RenderOneFrame(e); // first editor frame primes the headless frame pipeline; consumes 256 bytes
	RenderOneFrame(e); // second frame: 512 bytes consumed, the ~2800-byte raw line is still pending
	TASK_CHECK(!e.IsLineColorCurrent(0));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Default);
	const ImU32 stringCol = e.mPalette[(int)PI::String];
	TASK_CHECK(CountDrawVerticesWithColor(stringCol) == 0); // unfinished line draws Default

	int frames = 2;
	while (!AllLinesCurrent(e) && frames < 80)
	{
		RenderOneFrame(e);
		++frames;
	}
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(frames > 2); // completed over multiple frames, not the first budget window
	RenderOneFrame(e);
	TASK_CHECK(CountDrawVerticesWithColor(stringCol) > 0);

	std::vector<std::string> lines = e.GetTextLines();
	const int fake = (int)lines[0].find("/*");
	const int closeQ = (int)lines[0].rfind(")x\"") + 2;
	TASK_CHECK(e.GetLexicalColor(0, fake) == PI::String);
	TASK_CHECK(e.GetLexicalColor(0, closeQ) == PI::String);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(1, (int)lines[1].find("42")) == PI::Number);
	return 0;
}

static int frames_colorizer_toggle()
{
	ImGuiSession session;
	TE e = MakeCppEditor("// a line comment\nint x = 1;");
	DrainWork(e, 4096);
	RenderOneFrame(e); // prime the headless frame pipeline
	RenderOneFrame(e);
	const ImU32 commentCol = e.mPalette[(int)PI::Comment];
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) > 0);

	e.SetColorizerEnable(false);
	RenderOneFrame(e);
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) == 0); // Default display only
	TASK_CHECK(CountDrawVerticesWithColor(e.mPalette[(int)PI::Default]) > 0);

	// Re-enabling starts a fresh processable generation and colors return.
	e.SetColorizerEnable(true);
	TASK_CHECK(!e.IsLineColorCurrent(0));
	RenderOneFrame(e); // budget 4096 default -> drains the small document
	TASK_CHECK(AllLinesCurrent(e));
	TASK_CHECK(e.GetLexicalColor(0, 0) == PI::Comment);
	TASK_CHECK(CountDrawVerticesWithColor(commentCol) > 0);
	TASK_CHECK(e.GetLexicalColor(1, 0) == PI::Keyword);
	return 0;
}

static int frames_selection_delete_undo()
{
	ImGuiSession session;
	TE e = MakeCppEditor(kRawFixture);
	DrainWork(e, 4096);
	RenderOneFrame(e);
	RenderOneFrame(e);
	TASK_CHECK(ImGui::GetDrawData() != nullptr);
	TASK_CHECK(ImGui::GetDrawData()->TotalVtxCount > 0);

	e.SetSelection(TE::Coordinates(2, 0), TE::Coordinates(2, 3));
	TASK_CHECK(e.GetSelectedText() == "int");
	e.Delete();
	TASK_CHECK(e.GetTextLines()[2] == " number = 7;");
	RenderOneFrame(e); // the new generation is driven through the real Render path
	// Line 2 after deleting "int" is " number = 7;": the leading space is Default and
	// 'number' is an ordinary identifier token.
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Default);
	TASK_CHECK(e.GetLexicalColor(2, 1) == PI::Identifier);

	e.Undo();
	TASK_CHECK(e.GetTextLines()[2] == "int number = 7;");
	RenderOneFrame(e);
	DrainWork(e, 4096);
	TASK_CHECK(e.GetLexicalColor(2, 0) == PI::Keyword);
	TASK_CHECK(e.GetLexicalColor(0, 12) == PI::String);
	return 0;
}

// ---------------------------------------------------------------------------
// Case registry (task_support/driver.c)
// ---------------------------------------------------------------------------

static int case_raw_basic_fixture() { return raw_basic_fixture(); }
static int case_raw_empty_delimiter() { return raw_empty_delimiter(); }
static int case_raw_16_byte_delimiter() { return raw_sixteen_byte_delimiter(); }
static int case_raw_illegal_fallback() { return raw_illegal_opener_fallback(); }
static int case_raw_prefix_variants() { return raw_prefix_variants_and_boundary(); }
static int case_raw_similar_terminators() { return raw_similar_terminators(); }
static int case_raw_utf8() { return raw_utf8_content_and_comments(); }
static int case_raw_unclosed_eof() { return raw_unclosed_runs_to_eof(); }
static int case_raw_other_languages() { return raw_other_languages_disable_rule(); }

static int case_inc_api_contract() { return inc_api_contract(); }
static int case_inc_chunked() { return inc_chunked_budgets_identical(); }
static int case_inc_split_terminator() { return inc_terminator_split_by_budget(); }
static int case_inc_thousands() { return inc_thousands_lines_first_byte(); }
static int case_inc_long_raw() { return inc_long_raw_line_not_one_frame(); }
static int case_inc_last_line_restart() { return inc_last_line_edit_restarts_from_zero(); }
static int case_inc_edit_during_scan() { return inc_edit_during_scan_discards_old_state(); }
static int case_inc_newlines_regions() { return inc_insert_delete_newlines_two_regions(); }
static int case_inc_undo_redo() { return inc_undo_redo_terminator(); }

static int case_frames_stale() { return frames_stale_comment_hidden_while_incomplete(); }
static int case_frames_long_raw() { return frames_long_raw_multiframe(); }
static int case_frames_toggle() { return frames_colorizer_toggle(); }
static int case_frames_selection() { return frames_selection_delete_undo(); }

const struct task_case task_cases[] = {
	{ "raw", "basic_fixture_quotes_fake_comments", case_raw_basic_fixture },
	{ "raw", "empty_delimiter", case_raw_empty_delimiter },
	{ "raw", "sixteen_byte_delimiter_and_illegal17", case_raw_16_byte_delimiter },
	{ "raw", "illegal_opener_fallback", case_raw_illegal_fallback },
	{ "raw", "prefix_variants_predecessor_lowercase_u8", case_raw_prefix_variants },
	{ "raw", "similar_terminators", case_raw_similar_terminators },
	{ "raw", "utf8_content_and_comments", case_raw_utf8 },
	{ "raw", "unclosed_runs_to_eof", case_raw_unclosed_eof },
	{ "raw", "other_languages_disable_raw", case_raw_other_languages },

	{ "incremental", "api_contract_budget_zero_throw", case_inc_api_contract },
	{ "incremental", "chunked_budgets_identical_colors", case_inc_chunked },
	{ "incremental", "terminator_split_across_budget", case_inc_split_terminator },
	{ "incremental", "thousands_lines_first_byte", case_inc_thousands },
	{ "incremental", "long_raw_line_not_one_frame", case_inc_long_raw },
	{ "incremental", "last_line_edit_restarts_gen0", case_inc_last_line_restart },
	{ "incremental", "edit_during_scan_discards_old_state", case_inc_edit_during_scan },
	{ "incremental", "insert_delete_newlines_two_regions", case_inc_newlines_regions },
	{ "incremental", "undo_redo_terminator", case_inc_undo_redo },

	{ "frames", "stale_comment_hidden_while_incomplete", case_frames_stale },
	{ "frames", "long_raw_multiframe_render", case_frames_long_raw },
	{ "frames", "colorizer_toggle", case_frames_toggle },
	{ "frames", "selection_delete_undo_with_render", case_frames_selection },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
